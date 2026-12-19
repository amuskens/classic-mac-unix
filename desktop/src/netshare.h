#ifndef NETSHARE_H
#define NETSHARE_H
#include <sys/types.h>
#define NETWORK_DIR "/run/desk/Network"
#define SHARE_MAX 63
/* One request per helper. Only stdin carries credentials. */
struct net_request {
	char url[256], user[96], password[160];
	int disconnect;
};
struct net_result {
	int error;
	char name[SHARE_MAX+1];
};
int netmount_main(void);
int afp_mount(const char *path, const char *host, unsigned port, const char *volume,
              int ddp, uid_t uid, gid_t gid);
#endif
