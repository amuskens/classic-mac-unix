/* Private, non-setuid verifier for the native desktop. Keep the system
 * password database and crypt implementation shared with login and doas. */
#define _GNU_SOURCE
#include <crypt.h>
#include <pwd.h>
#include <shadow.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	if (getuid() || geteuid() || argc != 2) return 1;
	struct passwd *p = getpwnam(argv[1]);
	if (!p || p->pw_uid < 501 || p->pw_uid >= 60000 || p->pw_gid != 20) return 1;
	struct spwd *s = getspnam(argv[1]);
	long day = time(NULL) / 86400;
	if (!s || (s->sp_expire >= 0 && s->sp_expire <= day)) return 1;
	const char *hash = s->sp_pwdp;
	if (!hash || *hash == '!' || *hash == '*') return 1;
	if (!*hash) return 2; /* setup required, never a successful login */
	if (!s->sp_lstchg || (s->sp_max >= 0 && s->sp_lstchg > 0 && day > s->sp_lstchg + s->sp_max)) return 1;
	char pass[128];
	/* An empty pipe probes eligibility before locking. A disabled or
	 * expired account must never leave its owner stuck at the lock screen. */
	if (!fgets(pass, sizeof pass, stdin)) return feof(stdin) ? 3 : 1;
	pass[strcspn(pass, "\n")] = 0;
	if (!*pass) return 1;
	char *value = crypt(pass, hash);
	if (!value || value[0] == '*' || strlen(value) != strlen(hash)) return 1;
	unsigned diff = 0;
	for (size_t i = 0; hash[i]; i++) diff |= hash[i] ^ value[i];
	return diff != 0;
}
