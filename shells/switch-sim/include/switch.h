// A strict stand-in for the parts of libnx that GameSaveSync uses, so the real job and adapter code can run on a Mac.
// The rules it enforces are the ones the console enforced against us (see vs_world.cpp). Not a general libnx replacement.
#pragma once
#include <cstddef>
#include <cstdint>

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t s32;
typedef int64_t s64;
typedef u32 Result;

#define R_SUCCEEDED(rc) ((rc) == 0)
#define R_FAILED(rc) ((rc) != 0)
#define MAKERESULT(module, description) (((module) & 0x1FF) | ((description) & 0x1FFF) << 9)
enum { Module_Libnx = 345 };
enum { LibnxError_InitFail_SM = 2, LibnxError_InitFail_FS = 3 };
#define KERNEL_INVALID_HANDLE 0xE401u

void diagAbortWithResult(Result rc);

enum { AppletType_None = -2 };

// ---- version ----
struct SetSysFirmwareVersion { u8 major, minor, micro; };
#define MAKEHOSVERSION(major, minor, micro) (((major) & 0xFF) << 16 | ((minor) & 0xFF) << 8 | ((micro) & 0xFF))
#define HOSVER_MAJOR(v) (((v) >> 16) & 0xFF)
#define HOSVER_MINOR(v) (((v) >> 8) & 0xFF)
#define HOSVER_MICRO(v) ((v) & 0xFF)
u32 hosversionGet(void);
void hosversionSet(u32 v);
Result setsysInitialize(void);
void setsysExit(void);
Result setsysGetFirmwareVersion(SetSysFirmwareVersion *out);

// ---- service manager and time ----
Result smInitialize(void);
void smExit(void);
Result timeInitialize(void);
void timeExit(void);
void svcSleepThread(s64 nanoseconds);
u64 armGetSystemTick(void);
u64 armTicksToNs(u64 tick);
double vs_wall_now(void);   // simulator only: wall-clock seconds on the simulated console

// ---- files ----
struct FsFileSystem { int id; };
enum FsSaveDataSpaceId { FsSaveDataSpaceId_User = 1 };
enum FsSaveDataType { FsSaveDataType_Account = 1 };
struct AccountUid { u64 uid[2]; };
struct FsSaveDataAttribute { u64 application_id; AccountUid uid; FsSaveDataType save_data_type; };
Result fsInitialize(void);
void fsExit(void);
int fsdevMountSdmc(void);
void fsdevUnmountAll(void);
int fsdevUnmountDevice(const char *name);
Result fsdevCommitDevice(const char *name);
int fsdevMountDevice(const char *name, FsFileSystem fs);
Result fsOpenSaveDataFileSystem(FsFileSystem *out, FsSaveDataSpaceId space, const FsSaveDataAttribute *attr);

// ---- accounts ----
#define ACC_USER_LIST_SIZE 8
enum AccountServiceType { AccountServiceType_Application = 0, AccountServiceType_System = 1 };
Result accountInitialize(AccountServiceType type);
void accountExit(void);
Result accountListAllUsers(AccountUid *out, s32 count, s32 *total);
Result accountGetPreselectedUser(AccountUid *out);
struct AccountProfile { int id; AccountUid uid; };
struct AccountUserData { u8 unknown[0x80]; };
struct AccountProfileBase { AccountUid uid; u64 last_edit_timestamp; char nickname[0x20]; };
Result accountGetProfile(AccountProfile *out, AccountUid uid);
Result accountProfileGet(AccountProfile *profile, AccountUserData *userdata, AccountProfileBase *base);
void accountProfileClose(AccountProfile *profile);

// ---- power ----
enum PsmChargerType { PsmChargerType_Unconnected = 0, PsmChargerType_EnoughPower = 1 };
Result psmInitialize(void);
void psmExit(void);
Result psmGetChargerType(PsmChargerType *out);
Result psmGetBatteryChargePercentage(u32 *out);

// ---- network manager ----
enum NifmServiceType { NifmServiceType_User = 1 };
enum NifmInternetConnectionType { NifmInternetConnectionType_WiFi = 1 };
enum NifmInternetConnectionStatus { NifmInternetConnectionStatus_ConnectingUnknown1 = 0, NifmInternetConnectionStatus_Connected = 3 };
enum NifmRequestState { NifmRequestState_Invalid = 0, NifmRequestState_Pending = 1, NifmRequestState_Available = 3 };
struct NifmRequest { int id; };
Result nifmInitialize(NifmServiceType type);
void nifmExit(void);
Result nifmGetInternetConnectionStatus(NifmInternetConnectionType *type, u32 *strength, NifmInternetConnectionStatus *status);
Result nifmCreateRequest(NifmRequest *out, bool autoSubmit);
Result nifmRequestSubmit(NifmRequest *r);
Result nifmGetRequestState(NifmRequest *r, NifmRequestState *state);
void nifmRequestClose(NifmRequest *r);

// ---- process info ----
Result pmdmntInitialize(void);
void pmdmntExit(void);
Result pmdmntGetApplicationProcessId(u64 *pid);
Result pmdmntGetProcessId(u64 *pid, u64 programId);
Result pminfoInitialize(void);
void pminfoExit(void);
Result pminfoGetProgramId(u64 *programId, u64 pid);

// ---- sockets and TLS ----
enum BsdServiceType { BsdServiceType_User = 1 };
struct SocketInitConfig
{
    u32 tcp_tx_buf_size, tcp_rx_buf_size, tcp_tx_buf_max_size, tcp_rx_buf_max_size, udp_tx_buf_size, udp_rx_buf_size, sb_efficiency, num_bsd_sessions;
    BsdServiceType bsd_service_type;
};
Result socketInitialize(const SocketInitConfig *config);
void socketExit(void);

enum SslVersion { SslVersion_Auto = 0x1F };
enum SslOptionType { SslOptionType_DoNotCloseSocket = 0 };
enum SslVerifyOption { SslVerifyOption_PeerCa = 1, SslVerifyOption_HostName = 2, SslVerifyOption_DateCheck = 4 };
enum SslIoMode { SslIoMode_Blocking = 1 };
struct SslContext { int id; };
struct SslConnection { int id; int fd; unsigned verify; bool host; };
Result sslInitialize(u32 numSessions);
void sslExit(void);
Result sslCreateContext(SslContext *ctx, SslVersion version);
Result sslContextCreateConnection(SslContext *ctx, SslConnection *conn);
void sslContextClose(SslContext *ctx);
void sslConnectionClose(SslConnection *conn);
Result sslConnectionSetOption(SslConnection *conn, SslOptionType option, bool enable);
int socketSslConnectionSetSocketDescriptor(SslConnection *conn, int fd);
Result sslConnectionSetHostName(SslConnection *conn, const char *host, u32 size);
Result sslConnectionSetVerifyOption(SslConnection *conn, u32 options);
Result sslConnectionSetIoMode(SslConnection *conn, SslIoMode mode);
Result sslConnectionDoHandshake(SslConnection *conn, u32 *out_size, u32 *out_certs, void *cert_buf, u32 cert_buf_size);
Result sslConnectionWrite(SslConnection *conn, const void *buf, size_t size, u32 *out);
Result sslConnectionRead(SslConnection *conn, void *buf, size_t size, u32 *out);
