/* Host declarations for the WinCE EQ code. */
#ifndef TEST_WINDOWS_H
#define TEST_WINDOWS_H

#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

typedef uint32_t DWORD;
typedef int32_t LONG;
typedef wchar_t WCHAR;
typedef void *HANDLE;
typedef HANDLE HMODULE, HINSTANCE;
typedef int BOOL;
typedef DWORD ULONG, *PDWORD, *PULONG;
typedef void *LPVOID, *PVOID;
typedef WCHAR *LPWSTR;
typedef struct { int64_t QuadPart; } LARGE_INTEGER;
typedef struct { DWORD dwLowDateTime, dwHighDateTime; } FILETIME;

#define WINAPI
#define FALSE 0
#define TRUE 1
#define ERROR_SUCCESS 0u
#define NO_ERROR 0u
#define ERROR_ALREADY_EXISTS 183u
#define INFINITE UINT32_MAX
#define FILE_END 2u
#define INVALID_SET_FILE_POINTER UINT32_MAX
#define VK_LBUTTON 1u

#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)
#define INVALID_FILE_ATTRIBUTES UINT32_MAX
#define GENERIC_READ 0x80000000u
#define GENERIC_WRITE 0x40000000u
#define FILE_SHARE_READ 1u
#define FILE_ATTRIBUTE_NORMAL 0x80u
#define OPEN_EXISTING 3u
#define OPEN_ALWAYS 4u
#define CREATE_NEW 1u
#define CREATE_ALWAYS 2u
#define ERROR_FILE_NOT_FOUND 2u
#define ERROR_PATH_NOT_FOUND 3u
#define WAIT_OBJECT_0 0u
#define WAIT_TIMEOUT 258u
#define WAIT_FAILED UINT32_MAX

DWORD GetLastError(void);
DWORD GetTickCount(void);
HANDLE CreateFileW(const WCHAR *, DWORD, DWORD, void *, DWORD, DWORD, HANDLE);
DWORD GetFileSize(HANDLE, DWORD *);
int ReadFile(HANDLE, void *, DWORD, DWORD *, void *);
int WriteFile(HANDLE, const void *, DWORD, DWORD *, void *);
int FlushFileBuffers(HANDLE);
int CloseHandle(HANDLE);
DWORD GetFileAttributesW(const WCHAR *);
int DeleteFileW(const WCHAR *);
int MoveFileW(const WCHAR *, const WCHAR *);
LONG InterlockedExchange(volatile LONG *, LONG);
LONG InterlockedCompareExchange(volatile LONG *, LONG, LONG);
DWORD WaitForSingleObject(HANDLE, DWORD);
void Sleep(DWORD);
DWORD SetFilePointer(HANDLE, LONG, LONG *, DWORD);
BOOL QueryPerformanceCounter(LARGE_INTEGER *);
BOOL QueryPerformanceFrequency(LARGE_INTEGER *);
HMODULE LoadLibraryW(const WCHAR *);
BOOL FreeLibrary(HMODULE);
void (*GetProcAddressW(HMODULE, const WCHAR *))(void);
short GetAsyncKeyState(int);
HANDLE GetForegroundWindow(void);
HANDLE GetCurrentThread(void);
BOOL CeSetThreadPriority(HANDLE, int);
int CeGetThreadPriority(HANDLE);
BOOL GetThreadTimes(HANDLE, FILETIME *, FILETIME *, FILETIME *, FILETIME *);
HANDLE CreateThread(void *, size_t, DWORD (*)(void *), void *, DWORD, DWORD *);
BOOL SetEvent(HANDLE);
HANDLE CreateEventW(void *, BOOL, BOOL, const WCHAR *);
HANDLE CreateMutexW(void *, BOOL, const WCHAR *);

#endif
