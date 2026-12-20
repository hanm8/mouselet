/* main.c - mode dispatch. DESIGN.md section 9.3. */
#include "mouselet.h"
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    static const char v[] = "Mouselet " ML_VERSION "\n";
    const char *mode = argc > 1 ? argv[1] : "";
    if (!strcmp(mode, "--daemon")) return daemon_main(argc > 2 && !strcmp(argv[2], "-v"));
    if (!strcmp(mode, "--menubar")) return menubar_main();
    if (!strcmp(mode, "--version")) return write(1, v, sizeof v - 1) != sizeof v - 1;
    return ui_main();   /* also for "-psn_..." from LaunchServices */
}
