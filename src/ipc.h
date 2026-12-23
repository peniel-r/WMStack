#ifndef WMSTACK_IPC_H
#define WMSTACK_IPC_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include <windows.h>

constexpr UINT WM_WMSTACK_IPC = WM_APP + 0x54;

// Shared by the pipe thread and the main thread; whichever finishes last frees it
typedef struct {
    char          request[1024];
    char          reply[8192];
    HANDLE        done_event;
    volatile LONG refs;
} IpcRequest;

bool ipc_init(DWORD main_thread_id);
void ipc_shutdown(void);

// Must be called on the main thread when WM_WMSTACK_IPC is received. Releases the request.
void ipc_dispatch_request(IpcRequest *req, void (*on_reload)(void));

// Something visible to subscribers may have changed. Cheap when there are none.
void ipc_notify_change(void);

// Client entry point for `wmstack.exe msg <command> [arg]`.
int ipc_client_main(int argc, char *argv[]);

#endif // WMSTACK_IPC_H
