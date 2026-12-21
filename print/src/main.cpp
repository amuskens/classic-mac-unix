// One binary, two names (busybox style): macprintd (the service) and
// macprint (the command line client, a symbolic link).
#include <string.h>

int macprintd_main(int argc, char** argv);
int macprint_main(int argc, char** argv);

int main(int argc, char** argv)
{
    const char* n = argc > 0 && argv[0] ? strrchr(argv[0], '/') : 0;
    n = n ? n + 1 : (argc > 0 && argv[0] ? argv[0] : "");
    if (!strcmp(n, "macprint")) return macprint_main(argc, argv);
    return macprintd_main(argc, argv);
}
