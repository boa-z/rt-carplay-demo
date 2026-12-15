#pragma once

#include "linux_demo.h"
#include "rtaa/core.h"

#if defined(ANDROID_AUTO_DAEMON) && (defined(CARPLAY_USB) || defined(ANDROID_AUTO_WIRELESS)) && !defined(AA_HAS_MANAGER)
#define AA_HAS_MANAGER 1
#endif

typedef struct aa_manager aa_manager;

aa_manager *aa_manager_create(const demo_options_t *options, const char *route);
void aa_manager_destroy(aa_manager *manager);
int aa_manager_poll(aa_manager *manager, int policy, rtaa_transport *out, char device[96]);
int aa_manager_error(aa_manager *manager, int transport);
bool aa_manager_alive(aa_manager *manager);
void aa_manager_release(aa_manager *manager, int recovery);
int *aa_manager_recovery(aa_manager *manager);
uint64_t aa_manager_prompt(aa_manager *manager, char prompt[160]);
int aa_manager_confirm(aa_manager *manager, uint64_t id, bool accept);
int aa_manager_discover(aa_manager *manager);

#ifdef ANDROID_AUTO_DAEMON
bool aa_worker_cancelled(void);
int aa_worker_usb_device(const char *device);
void aa_worker_device(const char *device);
bool aa_worker_discover(void);
void aa_worker_prompt(const char *prompt, int64_t expires);
int aa_worker_decision(void);
#else
#define aa_worker_cancelled() (demo_stop != 0)
#endif
