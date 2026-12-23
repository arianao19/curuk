/*
 * ipc.h - single local control endpoint for the daemon
 */
#ifndef IPC_H
#define IPC_H

#include <stdbool.h>

bool ipc_server_start(void);
/* A daemon already answers on the endpoint (single-instance check). */
bool ipc_peer_alive(void);
void ipc_server_stop(void);
bool ipc_send_command(const char *cmd);
const char *ipc_endpoint(void);
bool ipc_dispatch_command(const char *line);
void ipc_dispatch(void);
int ipc_server_fd(void);

#endif /* IPC_H */
