#include "vs_world.hpp"

#include <switch.h>
#include <malloc.h>

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <malloc/malloc.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <new>
#include <set>

namespace fs = std::filesystem;

namespace
{
    vs::World g_world;
    constexpr u64 QLAUNCH = 0x0100000000001000ULL;

    std::string hex16(u64 v) { char b[20]; std::snprintf(b, sizeof(b), "%016llx", static_cast<unsigned long long>(v)); return b; }
    std::string uid_hex(const AccountUid &u) { char b[40]; std::snprintf(b, sizeof(b), "%016llx%016llx", static_cast<unsigned long long>(u.uid[0]), static_cast<unsigned long long>(u.uid[1])); return b; }
    AccountUid user_uid(int index) { return AccountUid{{0x1000u + static_cast<u64>(index), 0xABCDu}}; }
    int user_index(const AccountUid &u) { return u.uid[1] == 0xABCDu && u.uid[0] >= 0x1000u ? static_cast<int>(u.uid[0] - 0x1000u) : -1; }

    // A service can only be started while the process has a service-manager session open (the console answers 0xE401 otherwise).
    bool service_up(const char *name)
    {
        vs::World &w = g_world;
        std::lock_guard<std::mutex> lock(w.lock);
        if (w.sm_sessions <= 0) { w.violations.push_back(std::string("service ") + name + " started with no service-manager session open"); return false; }
        w.services.insert(name);
        return true;
    }
    void service_down(const char *name) { std::lock_guard<std::mutex> lock(g_world.lock); g_world.services.erase(name); }
    bool is_up(const char *name) { std::lock_guard<std::mutex> lock(g_world.lock); return g_world.services.count(name) > 0; }
} // namespace

// ---- heap accounting (operator new only; a Mac's thread stacks and libc are not the console's 2 MiB) ----
// Each block carries a 16-byte header with its size and whether it counts. The test's own threads and the events it fires (the fake Mac uploading a
// save) are not the job, so what they allocate is left out.
namespace
{
    thread_local bool t_in_harness = false;
    bool harness_now()
    {
        if (t_in_harness) { return true; }
        const int n = g_world.harness_count.load();
        const std::thread::id me = std::this_thread::get_id();
        for (int i = 0; i < n && i < 8; ++i) { if (g_world.harness_threads[i] == me) { return true; } }
        return false;
    }
    struct BlockHeader { size_t size; size_t counted; };
}
void *operator new(size_t size)
{
    void *raw = std::malloc(sizeof(BlockHeader) + (size ? size : 1));
    if (!raw) { throw std::bad_alloc(); }
    BlockHeader *h = static_cast<BlockHeader *>(raw);
    h->size = size; h->counted = harness_now() ? 0 : 1;
    if (h->counted)
    {
        const size_t now = (g_world.heap_now += size);
        size_t peak = g_world.heap_peak;
        while (now > peak && !g_world.heap_peak.compare_exchange_weak(peak, now)) {}
    }
    return h + 1;
}
void operator delete(void *p) noexcept
{
    if (!p) { return; }
    BlockHeader *h = static_cast<BlockHeader *>(p) - 1;
    if (h->counted) { g_world.heap_now -= h->size; }
    std::free(h);
}
void operator delete(void *p, size_t) noexcept { operator delete(p); }
void *operator new[](size_t size) { return operator new(size); }
void operator delete[](void *p) noexcept { operator delete(p); }
void operator delete[](void *p, size_t) noexcept { operator delete(p); }
struct mallinfo mallinfo(void) { struct mallinfo info; info.uordblks = static_cast<int>(g_world.heap_now); return info; }

namespace vs
{
    World &world() { return g_world; }

    double World::now() { return std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count() * scale; }

    void World::at(double seconds, std::function<void()> fn) { std::lock_guard<std::mutex> guard(lock); events.push_back({seconds, std::move(fn), false}); }

    void World::run_due_events()
    {
        const double t = now();
        for (;;)
        {
            std::function<void()> fn;
            {
                std::lock_guard<std::mutex> guard(lock);
                for (Event &e : events) { if (!e.fired && e.at <= t) { e.fired = true; fn = e.fn; break; } }
            }
            if (!fn) { return; }
            t_in_harness = true;
            fn();   // outside the lock: events change world state themselves
            t_in_harness = false;
        }
    }

    void World::start_game(const std::string &titleHex)
    {
        std::lock_guard<std::mutex> guard(lock);
        if (mounted && mounted_title == titleHex) { violations.push_back("game " + titleHex + " started while the job still held its save open (the game could not open its own save)"); }
        title = titleHex;
    }

    void World::violate(const std::string &what) { std::lock_guard<std::mutex> guard(lock); violations.push_back(what); }

    std::string World::save_dir(const std::string &titleHex, int user) const { return root + "/.saves/" + titleHex + "/" + uid_hex(user_uid(user)); }

    void World::put_save(const std::string &titleHex, int user, const std::map<std::string, std::string> &files)
    {
        const std::string dir = save_dir(titleHex, user);
        fs::remove_all(dir);
        for (const auto &[path, data] : files)
        {
            fs::create_directories(fs::path(dir + "/" + path).parent_path());
            std::ofstream(dir + "/" + path, std::ios::binary) << data;
        }
        fs::create_directories(dir);
    }

    std::map<std::string, std::string> World::read_save(const std::string &titleHex, int user)
    {
        std::map<std::string, std::string> out;
        const std::string dir = save_dir(titleHex, user);
        if (!fs::exists(dir)) { return out; }
        for (const auto &entry : fs::recursive_directory_iterator(dir))
        {
            if (!entry.is_regular_file()) { continue; }
            std::ifstream in(entry.path(), std::ios::binary);
            out[fs::relative(entry.path(), dir).string()] = std::string(std::istreambuf_iterator<char>(in), {});
        }
        return out;
    }

    void reset(const std::string &directory)
    {
        fs::remove_all(directory);
        fs::create_directories(directory + "/sdmc:");
        fs::create_directories(directory + "/romfs:");
        fs::create_directories(directory + "/.saves");
        if (chdir(directory.c_str()) != 0) { std::perror("chdir"); std::exit(2); }
        g_world.root  = fs::current_path().string();
        g_world.began = std::chrono::steady_clock::now();
        g_world.main_thread = std::this_thread::get_id();
    }
} // namespace vs

using vs::world;

// ---- libnx functions ----------------------------------------------------------------------------------------------

void diagAbortWithResult(Result rc) { g_world.violate("job aborted with result " + std::to_string(rc)); throw vs::Done{}; }

static u32 g_hos = MAKEHOSVERSION(19, 0, 1);
u32 hosversionGet(void) { return g_hos; }
void hosversionSet(u32 v) { g_hos = v; }
Result setsysInitialize(void) { return service_up("set:sys") ? 0 : KERNEL_INVALID_HANDLE; }
void setsysExit(void) { service_down("set:sys"); }
Result setsysGetFirmwareVersion(SetSysFirmwareVersion *out) { out->major = 19; out->minor = 0; out->micro = 1; return 0; }
extern "C" void __libnx_init_time(void) {}

Result smInitialize(void) { std::lock_guard<std::mutex> l(g_world.lock); ++g_world.sm_sessions; return 0; }
void smExit(void) { std::lock_guard<std::mutex> l(g_world.lock); if (g_world.sm_sessions > 0) { --g_world.sm_sessions; } }
Result timeInitialize(void) { return service_up("time") ? 0 : KERNEL_INVALID_HANDLE; }
void timeExit(void) { service_down("time"); }

void svcSleepThread(s64 ns)
{
    vs::World &w = g_world;
    const bool isMain = std::this_thread::get_id() == w.main_thread;
    if (isMain)
    {
        w.run_due_events();
        if (w.now() >= w.end_at) { throw vs::Done{}; }
    }
    const double real = std::min(static_cast<double>(ns) / 1e9 / w.scale, 0.25);
    std::this_thread::sleep_for(std::chrono::duration<double>(std::max(real, 0.0005)));
    if (isMain) { w.run_due_events(); }
}
u64 armGetSystemTick(void) { return static_cast<u64>(g_world.now() * 1e9) * 12 / 625; }
double vs_wall_now(void) { return 1.8e9 + g_world.now(); }
u64 armTicksToNs(u64 tick) { return tick * 625 / 12; }

void diag_dummy(void) {}

// ---- files and save data ----
Result fsInitialize(void) { return service_up("fs") ? 0 : KERNEL_INVALID_HANDLE; }
void fsExit(void) { service_down("fs"); }
int fsdevMountSdmc(void) { return 0; }
void fsdevUnmountAll(void) { fsdevUnmountDevice("gsssave"); }

Result fsOpenSaveDataFileSystem(FsFileSystem *out, FsSaveDataSpaceId, const FsSaveDataAttribute *attr)
{
    vs::World &w = g_world;
    if (!is_up("fs")) { w.violate("save data opened without the file-system service"); return KERNEL_INVALID_HANDLE; }
    const std::string title = hex16(attr->application_id);
    const int user          = user_index(attr->uid);
    std::lock_guard<std::mutex> l(w.lock);
    if (w.title == title) { w.violations.push_back("save data of " + title + " opened while the game is running"); return 0x2E2602; }   // sharing violation
    if (user < 0 || user >= w.user_count || !fs::exists(w.save_dir(title, user))) { return 0x7D402; }                                     // no such save
    out->id = w.next_fs++;
    w.opened[out->id] = {title, user};
    return 0;
}

// The mount is a working copy in the folder "gsssave:"; only fsdevCommitDevice makes changes permanent (as on the console).
int fsdevMountDevice(const char *name, FsFileSystem fsys)
{
    vs::World &w = g_world;
    if (std::string(name) != "gsssave") { return -1; }
    std::lock_guard<std::mutex> l(w.lock);
    auto found = w.opened.find(fsys.id);
    if (found == w.opened.end()) { return -1; }
    if (w.mounted) { w.violations.push_back("a second save was mounted over the first"); return -1; }
    fs::remove_all("gsssave:");
    fs::copy(w.save_dir(found->second.first, found->second.second), "gsssave:", fs::copy_options::recursive);
    fs::create_directories("gsssave:");
    w.mounted = true; w.mounted_title = found->second.first; w.mounted_user = found->second.second; w.last_user_mounted = found->second.second;
    ++w.mounts;
    return 0;
}

Result fsdevCommitDevice(const char *name)
{
    vs::World &w = g_world;
    if (std::string(name) != "gsssave") { return 1; }
    std::lock_guard<std::mutex> l(w.lock);
    if (!w.mounted) { return 2; }
    if (w.commit_fails) { return 0x2B02; }
    const std::string dir = w.save_dir(w.mounted_title, w.mounted_user);
    if (w.journal_limit > 0)
    {
        // The console journals changes: the bytes added or changed since the last commit have to fit in the journal, or the commit fails. A file that
        // only grew counts for what was added; a file that is already committed under another name (a rename) costs nothing.
        auto slurp = [](const fs::path &p) { std::ifstream in(p, std::ios::binary); return std::string(std::istreambuf_iterator<char>(in), {}); };
        std::set<std::string> committed;
        std::map<std::string, std::string> before;
        if (fs::exists(dir)) { for (const auto &e : fs::recursive_directory_iterator(dir)) { if (e.is_regular_file()) { std::string c = slurp(e.path()); committed.insert(c); before[fs::relative(e.path(), dir).string()] = std::move(c); } } }
        size_t pending = 0;
        for (const auto &e : fs::recursive_directory_iterator("gsssave:"))
        {
            if (!e.is_regular_file()) { continue; }
            const std::string now = slurp(e.path());
            const auto old = before.find(fs::relative(e.path(), "gsssave:").string());
            if (old != before.end() && old->second == now) { continue; }
            if (committed.count(now)) { continue; }
            if (old != before.end() && now.size() > old->second.size() && now.compare(0, old->second.size(), old->second) == 0) { pending += now.size() - old->second.size(); }
            else { pending += now.size(); }
        }
        if (pending > w.journal_limit) { ++w.journal_overflows; return 0x2B03; }
    }
    fs::remove_all(dir);
    fs::copy("gsssave:", dir, fs::copy_options::recursive);
    fs::create_directories(dir);
    ++w.commits;
    
    return 0;
}

int fsdevUnmountDevice(const char *name)
{
    vs::World &w = g_world;
    if (std::string(name) != "gsssave") { return -1; }
    std::lock_guard<std::mutex> l(w.lock);
    if (!w.mounted) { return 0; }
    // Anything written since the last commit is thrown away: compare the working copy with the committed one.
    const std::string dir = w.save_dir(w.mounted_title, w.mounted_user);
    auto snapshot = [](const std::string &d)
    {
        std::map<std::string, std::string> m;
        if (!fs::exists(d)) { return m; }
        for (const auto &e : fs::recursive_directory_iterator(d)) { if (e.is_regular_file()) { std::ifstream in(e.path(), std::ios::binary); m[fs::relative(e.path(), d).string()] = std::string(std::istreambuf_iterator<char>(in), {}); } }
        return m;
    };
    if (snapshot("gsssave:") != snapshot(dir)) { ++w.unmounts_uncommitted; }
    fs::remove_all("gsssave:");
    w.mounted = false; w.mounted_title.clear(); w.mounted_user = -1;
    return 0;
}

// ---- accounts ----
Result accountInitialize(AccountServiceType type)
{
    vs::World &w = g_world;
    if (type == AccountServiceType_Application && !w.application_account_allowed)
    {
        if (!is_up("sm")) { /* the check order on the console: permission first */ }
        return 0x2C7C;   // a process that is not an application may not use acc:u0
    }
    return service_up("acc") ? 0 : KERNEL_INVALID_HANDLE;
}
void accountExit(void) { service_down("acc"); }
Result accountListAllUsers(AccountUid *out, s32, s32 *total)
{
    if (!is_up("acc")) { g_world.violate("accounts listed without the account service"); return KERNEL_INVALID_HANDLE; }
    *total = g_world.user_count;
    for (int i = 0; i < g_world.user_count; ++i) { out[i] = user_uid(i); }
    return 0;
}
Result accountGetPreselectedUser(AccountUid *) { return 0x1; }
Result accountGetProfile(AccountProfile *out, AccountUid uid)
{
    if (!is_up("acc")) { g_world.violate("profile read without the account service"); return KERNEL_INVALID_HANDLE; }
    out->id = 1; out->uid = uid; return 0;
}
Result accountProfileGet(AccountProfile *profile, AccountUserData *, AccountProfileBase *base)
{
    const int index = user_index(profile->uid);
    base->uid = profile->uid;
    std::snprintf(base->nickname, sizeof(base->nickname), "%s", index == 0 ? "Caleb" : index == 1 ? "Guest" : "Other");
    return 0;
}
void accountProfileClose(AccountProfile *) {}   // a background job has none

// ---- power ----
Result psmInitialize(void) { return service_up("psm") ? 0 : KERNEL_INVALID_HANDLE; }
void psmExit(void) { service_down("psm"); }
Result psmGetChargerType(PsmChargerType *out) { *out = g_world.charging ? PsmChargerType_EnoughPower : PsmChargerType_Unconnected; return 0; }
Result psmGetBatteryChargePercentage(u32 *out) { *out = static_cast<u32>(g_world.battery); return 0; }

// ---- network manager ----
Result nifmInitialize(NifmServiceType) { return service_up("nifm") ? 0 : KERNEL_INVALID_HANDLE; }
void nifmExit(void) { service_down("nifm"); }
Result nifmGetInternetConnectionStatus(NifmInternetConnectionType *type, u32 *strength, NifmInternetConnectionStatus *status)
{
    if (!is_up("nifm")) { g_world.violate("network status read without the network manager"); return KERNEL_INVALID_HANDLE; }
    *type = NifmInternetConnectionType_WiFi; *strength = 3;
    *status = g_world.net_up ? NifmInternetConnectionStatus_Connected : NifmInternetConnectionStatus_ConnectingUnknown1;
    return 0;
}
Result nifmCreateRequest(NifmRequest *r, bool) { if (!is_up("nifm")) { return KERNEL_INVALID_HANDLE; } r->id = 1; return 0; }
Result nifmRequestSubmit(NifmRequest *) { return 0; }
Result nifmGetRequestState(NifmRequest *, NifmRequestState *state) { *state = g_world.net_up ? NifmRequestState_Available : NifmRequestState_Pending; return 0; }
void nifmRequestClose(NifmRequest *) {}

// ---- process info ----
Result pmdmntInitialize(void) { return service_up("pm:dmnt") ? 0 : KERNEL_INVALID_HANDLE; }
void pmdmntExit(void) { service_down("pm:dmnt"); }
Result pmdmntGetApplicationProcessId(u64 *pid)
{
    if (!is_up("pm:dmnt")) { g_world.violate("process list read without pm:dmnt"); return KERNEL_INVALID_HANDLE; }
    std::lock_guard<std::mutex> l(g_world.lock);
    if (g_world.title.empty()) { return 0x20F; }
    *pid = 0x80; return 0;
}
Result pmdmntGetProcessId(u64 *pid, u64 programId)
{
    if (!is_up("pm:dmnt")) { g_world.violate("process list read without pm:dmnt"); return KERNEL_INVALID_HANDLE; }
    std::lock_guard<std::mutex> l(g_world.lock);
    if (programId == QLAUNCH && g_world.home_up) { *pid = 0x60; return 0; }
    return 0x20F;
}
Result pminfoInitialize(void) { return service_up("pm:info") ? 0 : KERNEL_INVALID_HANDLE; }
void pminfoExit(void) { service_down("pm:info"); }
Result pminfoGetProgramId(u64 *programId, u64 pid)
{
    if (!is_up("pm:info")) { g_world.violate("program id read without pm:info"); return KERNEL_INVALID_HANDLE; }
    if (pid != 0x80) { return 0x20F; }
    *programId = std::strtoull(g_world.title.c_str(), nullptr, 16);
    return 0;
}

// ---- sockets, address lookup, TLS ----
Result socketInitialize(const SocketInitConfig *) { return service_up("bsd") ? 0 : KERNEL_INVALID_HANDLE; }
void socketExit(void) { service_down("bsd"); }

// The address-lookup service has no start-up call; every lookup asks the service manager for it. With no session open the console
// answered "System busy, try again" (code 11), which is what this reproduces.
int vs_getaddrinfo(const char *host, const char *service, const struct addrinfo *hints, struct addrinfo **res)
{
    vs::World &w = g_world;
    {
        std::lock_guard<std::mutex> l(w.lock);
        if (w.sm_sessions <= 0) { ++w.dns_refused_sm_closed; return 11; }
        if (!w.services.count("bsd")) { w.violations.push_back("address lookup without the socket service"); return EAI_FAIL; }
        if (!w.net_up) { ++w.dns_refused_offline; return EAI_AGAIN; }
        ++w.dns_ok;
    }
    if (std::string(host).find("googleapis.com") == std::string::npos) { return EAI_NONAME; }
    return ::getaddrinfo("127.0.0.1", service, hints, res);
}

int vs_connect(int fd, const struct sockaddr *addr, socklen_t len)
{
    sockaddr_in copy;
    std::memcpy(&copy, addr, std::min<size_t>(len, sizeof(copy)));
    if (copy.sin_family == AF_INET && ntohs(copy.sin_port) == 443 && g_world.server_port > 0) { copy.sin_port = htons(static_cast<uint16_t>(g_world.server_port)); }   // "Google" is the fake server
    return ::connect(fd, reinterpret_cast<sockaddr *>(&copy), sizeof(copy));
}

static int g_sslSessions = 0;
Result sslInitialize(u32 n) { if (!service_up("ssl")) { return KERNEL_INVALID_HANDLE; } g_sslSessions = static_cast<int>(n); return 0; }
void sslExit(void) { service_down("ssl"); }
Result sslCreateContext(SslContext *ctx, SslVersion) { if (!is_up("ssl")) { g_world.violate("TLS context without the TLS service"); return KERNEL_INVALID_HANDLE; } ctx->id = 1; return 0; }
Result sslContextCreateConnection(SslContext *, SslConnection *conn)
{
    std::lock_guard<std::mutex> l(g_world.lock);
    if (g_world.tls_connections_open >= g_sslSessions - 1) { g_world.violations.push_back("more TLS connections than sessions were asked for"); return 0x1; }
    ++g_world.tls_connections_open;
    conn->id = 1; conn->fd = -1; conn->verify = 0; conn->host = false;
    return 0;
}
void sslContextClose(SslContext *) {}
void sslConnectionClose(SslConnection *) { std::lock_guard<std::mutex> l(g_world.lock); if (g_world.tls_connections_open > 0) { --g_world.tls_connections_open; } }
Result sslConnectionSetOption(SslConnection *, SslOptionType, bool) { return 0; }
int socketSslConnectionSetSocketDescriptor(SslConnection *conn, int fd) { conn->fd = fd; return 0; }
Result sslConnectionSetHostName(SslConnection *conn, const char *, u32) { conn->host = true; return 0; }
Result sslConnectionSetVerifyOption(SslConnection *conn, u32 options) { conn->verify = options; return 0; }
Result sslConnectionSetIoMode(SslConnection *, SslIoMode) { return 0; }
Result sslConnectionDoHandshake(SslConnection *conn, u32 *, u32 *, void *, u32)
{
    if (conn->fd < 0) { g_world.violate("TLS handshake with no socket"); return 0x2; }
    if (!conn->host) { g_world.violate("TLS handshake without a host name set"); }
    const unsigned all = SslVerifyOption_PeerCa | SslVerifyOption_HostName | SslVerifyOption_DateCheck;
    if ((conn->verify & all) != all) { g_world.violate("TLS handshake with certificate checking (peer, host name, date) not fully on"); }
    if (g_world.clock_wrong && (conn->verify & SslVerifyOption_DateCheck)) { return 0xCC01; }   // the certificate looks expired or not yet valid
    ++g_world.handshakes;
    return 0;   // the fake server speaks plain HTTP: there is no real certificate to check
}
Result sslConnectionWrite(SslConnection *conn, const void *buf, size_t size, u32 *out)
{
    const ssize_t n = ::send(conn->fd, buf, size, 0);
    if (n <= 0) { return 0x1; }
    *out = static_cast<u32>(n);
    return 0;
}
Result sslConnectionRead(SslConnection *conn, void *buf, size_t size, u32 *out)
{
    const ssize_t n = ::recv(conn->fd, buf, size, 0);
    if (n < 0) { return 0x1; }
    *out = static_cast<u32>(n);
    return 0;
}
