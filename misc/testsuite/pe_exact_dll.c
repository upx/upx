#include <windows.h>

#if defined(_MSC_VER)
#define THREAD_LOCAL __declspec(thread)
#else
#define THREAD_LOCAL __thread
#endif

static LONG process_attach_count;
static THREAD_LOCAL volatile int tls_value = 37;
// Keep small release DLLs compressible even after adding the decoder stub.
static const volatile unsigned char payload[32 * 1024] = {1};

extern __declspec(dllexport) BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved);
extern __declspec(dllexport) int pe_exact_dll_status(void);
extern __declspec(dllexport) int pe_exact_dll_tls_add(int value);

__declspec(dllexport) BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
    (void) instance;
    (void) reserved;
    if (reason == DLL_PROCESS_ATTACH)
        process_attach_count++;
    return TRUE;
}

__declspec(dllexport) int pe_exact_dll_status(void) {
    return process_attach_count == 1 && payload[0] == 1;
}

__declspec(dllexport) int pe_exact_dll_tls_add(int value) {
    tls_value += value;
    return tls_value;
}
