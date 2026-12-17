// A folder with an entry that cannot be inspected (a broken link) must still list: the pickers use this to browse the card.
#include "platform.hpp"
#include <cstdio>
#include <cstdlib>
#include <unistd.h>
int main()
{
    char tmpl[] = "/tmp/gss-ch-XXXXXX";
    const std::string dir = mkdtemp(tmpl);
    std::system(("mkdir '" + dir + "/Game Boy Advance (GBA)' && touch '" + dir + "/a.sh' && ln -s /does/not/exist '" + dir + "/broken'").c_str());
    gssdesktop::PosixFiles files;
    std::vector<gss::DirEntry> kids;
    const bool ok = files.children(dir, kids);
    int dirs = 0, names = static_cast<int>(kids.size());
    for (const auto &k : kids) { if (k.is_dir) { ++dirs; } }
    std::printf("children ok=%d entries=%d dirs=%d\n", ok, names, dirs);
    std::system(("rm -r '" + dir + "'").c_str());
    return (ok && names == 3 && dirs == 1) ? 0 : 1;
}
