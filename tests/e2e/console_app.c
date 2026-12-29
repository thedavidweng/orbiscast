/* Runs one account action the way the console app does. Exits 0 when the app would report success. */
#include "../../launcher/daemon_client.h"

int main(int argc, char **argv) {
  if (argc < 4) {
    return 2;
  }
  uint16_t port = (uint16_t)atoi(argv[1]);
  const char *action = argv[2], *service = argv[3];
  if (strcmp(action, "sign-in") == 0 && argc == 5) {
    oc_accounts_t account = {.tw_token = "app-token", .tw_refresh = "app-refresh", .tw_id = "42", .tw_login = "app_user", .yt_name = "App \"Channel\""};
    return account_sign_in(port, service, &account, argv[4]) != 0;
  }
  if (strcmp(action, "select") == 0) {
    return account_select(port, service) != 0;
  }
  if (strcmp(action, "sign-out") == 0) {
    return account_sign_out(port, service) != 0;
  }
  if (strcmp(action, "key") == 0 && argc == 5) {
    char toast[128];
    save_manual_dest(port, service, argv[4], toast, sizeof(toast));
    puts(toast);
    return strstr(toast, "saved on the console") == NULL;
  }
  return 2;
}
