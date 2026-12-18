// rgvpad: a virtual copy of the RG34XX SP's controller (uinput), driven through a FIFO, so a test run from a computer can press buttons in ANY program
// (NextUI, a game, GameSaveSync). Writing into the real controller's /dev/input/event1 does not work (the events are dropped), a new device does.
// Usage: rgvpad [fifo]        (default /tmp/rgvpad.fifo)   then:  echo "down 120" > /tmp/rgvpad.fifo     (names as in rgpress.sh: a b x y l1 r1 l2 r2 select start menu up down left right)
#include <fcntl.h>
#include <linux/uinput.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int fd;
static void emit(int type, int code, int value)
{
    struct input_event e;
    memset(&e, 0, sizeof e);
    e.type = type; e.code = code; e.value = value;
    if (write(fd, &e, sizeof e) < 0) { perror("write"); }
}
static void sync_(void) { emit(EV_SYN, SYN_REPORT, 0); }

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "/tmp/rgvpad.fifo";
    fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (fd < 0) { perror("/dev/uinput"); return 1; }
    ioctl(fd, UI_SET_EVBIT, EV_KEY);
    for (int code = 304; code <= 316; ++code) { ioctl(fd, UI_SET_KEYBIT, code); }
    ioctl(fd, UI_SET_EVBIT, EV_ABS);
    struct uinput_user_dev dev;
    memset(&dev, 0, sizeof dev);
    snprintf(dev.name, UINPUT_MAX_NAME_SIZE, "ANBERNIC-keys");   // the real pad's name and ids: SDL then gives it the real pad's button mapping
    dev.id.bustype = 0x19; dev.id.vendor = 1; dev.id.product = 1; dev.id.version = 0x100;
    for (int a = 2; a <= 5; ++a) { ioctl(fd, UI_SET_ABSBIT, a); dev.absmin[a] = -32767; dev.absmax[a] = 32767; }
    for (int a = 16; a <= 17; ++a) { ioctl(fd, UI_SET_ABSBIT, a); dev.absmin[a] = -1; dev.absmax[a] = 1; }
    if (write(fd, &dev, sizeof dev) < 0 || ioctl(fd, UI_DEV_CREATE) < 0) { perror("create"); return 1; }
    unlink(path);
    if (mkfifo(path, 0600) != 0) { perror("mkfifo"); return 1; }
    fprintf(stderr, "rgvpad ready, commands on %s\n", path);
    for (;;)
    {
        FILE *f = fopen(path, "r");           // blocks until someone writes
        if (!f) { sleep(1); continue; }
        char line[128];
        while (fgets(line, sizeof line, f))
        {
            char name[32] = ""; int hold = 120;
            if (sscanf(line, "%31s %d", name, &hold) < 1) { continue; }
            int key = -1, axis = -1, dir = 0;
            if (!strcmp(name, "a")) key = 304; else if (!strcmp(name, "b")) key = 305;   /* as NextUI and SDL read this pad: 304 is A, 305 is B */ else if (!strcmp(name, "x")) key = 307; else if (!strcmp(name, "y")) key = 308;
            else if (!strcmp(name, "l1")) key = 310; else if (!strcmp(name, "r1")) key = 311; else if (!strcmp(name, "l2")) key = 312; else if (!strcmp(name, "r2")) key = 313;
            else if (!strcmp(name, "select")) key = 314; else if (!strcmp(name, "start")) key = 315; else if (!strcmp(name, "menu")) key = 316;
            else if (!strcmp(name, "up")) { axis = 17; dir = -1; } else if (!strcmp(name, "down")) { axis = 17; dir = 1; }
            else if (!strcmp(name, "left")) { axis = 16; dir = -1; } else if (!strcmp(name, "right")) { axis = 16; dir = 1; }
            else if (!strcmp(name, "quit")) { ioctl(fd, UI_DEV_DESTROY); return 0; }
            else { continue; }
            if (key >= 0) { emit(EV_KEY, key, 1); sync_(); usleep(hold * 1000); emit(EV_KEY, key, 0); sync_(); }
            else { emit(EV_ABS, axis, dir); sync_(); usleep(hold * 1000); emit(EV_ABS, axis, 0); sync_(); }
            usleep(150000);
        }
        fclose(f);
    }
}
