/* main.c - mode dispatch. DESIGN.md section 9.3. */
#include "mouselet.h"

#include <string.h>
#include <unistd.h>

#ifndef ML_VERSION
#define ML_VERSION "dev"
#endif
static const char VERSION_LINE[] = "Mouselet " ML_VERSION "\n";

int main(int argc, char **argv)
{
    if (argc > 1) {
        if (!strcmp(argv[1], "--daemon"))
            return daemon_main(argc > 2 && !strcmp(argv[2], "-v"));
        if (!strcmp(argv[1], "--menubar"))
            return menubar_main();
        if (!strcmp(argv[1], "--version"))
            return write(1, VERSION_LINE, sizeof VERSION_LINE - 1) != sizeof VERSION_LINE - 1;
    }
    return ui_main();   /* also for "-psn_..." from LaunchServices */
}
