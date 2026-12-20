/* A real 68k application. Do not set the working directory here. */
#include <Files.h>
#include <Processes.h>
#include <stdio.h>
#include <string.h>

static int check(short ref, const char *expected)
{
    char data[4];
    long length = sizeof data;
    OSErr err = FSRead(ref, &length, data);
    FSClose(ref);
    if (err) return err;
    return length == sizeof data && !memcmp(data, expected, sizeof data) ? 0 : 1;
}

int main(void)
{
    short ref;
    ConstStringPtr sibling = (ConstStringPtr)"\pGame Data";
    ConstStringPtr nested = (ConstStringPtr)"\p:Assets:Map";
    int direct = FSOpen(sibling, 0, &ref);
    if (!direct) direct = check(ref, "GAME");
    int child = HOpen(0, 0, nested, fsRdPerm, &ref);
    if (!child) child = check(ref, "LAND");
    int fork = HOpenRF(0, 0, nested, fsRdPerm, &ref);
    if (!fork) fork = check(ref, "FORK");

    /* Also test applications that explicitly use their executable's parent. */
    ProcessSerialNumber psn;
    ProcessInfoRec info = {0};
    FSSpec app;
    info.processInfoLength = sizeof info;
    info.processAppSpec = &app;
    int parent = GetCurrentProcess(&psn);
    if (!parent) parent = GetProcessInformation(&psn, &info);
    if (!parent) parent = HOpen(app.vRefNum, app.parID, sibling, fsRdPerm, &ref);
    if (!parent) parent = check(ref, "GAME");

    ConstStringPtr report = (ConstStringPtr)"\pUnix:RelativeResults";
    char results[100];
    long count = sprintf(results, "sibling=%d nested=%d resource=%d parent=%d\n",
                         direct, child, fork, parent);
    if (HOpen(0, 0, report, fsRdWrPerm, &ref)) return 1;
    FSWrite(ref, &count, results);
    FSClose(ref);
    return 0;
}
