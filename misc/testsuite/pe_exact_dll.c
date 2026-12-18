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
static PVOID attach_module;
static LONG attach_callbacks;
static BOOL callback_before_entry;

static void NTAPI tls_callback(PVOID module, DWORD reason, PVOID reserved) {
    (void) reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        attach_module = module;
        attach_callbacks++;
    }
}

#if defined(_MSC_VER)
#pragma section(".CRT$XLB", read)
__declspec(allocate(".CRT$XLB")) static PIMAGE_TLS_CALLBACK volatile callback_entry = tls_callback;
#else
static PIMAGE_TLS_CALLBACK volatile callback_entry __attribute__((section(".CRT$XLB"), used)) =
    tls_callback;
#endif

extern __declspec(dllexport) BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved);
extern __declspec(dllexport) int pe_exact_dll_status(HMODULE module);
extern __declspec(dllexport) int pe_exact_dll_tls_add(int value);

__declspec(dllexport) BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
    (void) reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        callback_before_entry = attach_callbacks == 1 && attach_module == instance;
        process_attach_count++;
    }
    return TRUE;
}

__declspec(dllexport) int pe_exact_dll_status(HMODULE module) {
    return process_attach_count == 1 && payload[0] == 1 &&
           (!module || (callback_entry == tls_callback && callback_before_entry &&
                        attach_callbacks == 1 && attach_module == module));
}

__declspec(dllexport) int pe_exact_dll_tls_add(int value) {
    tls_value += value;
    return tls_value;
}
