/*
 * dinput_impl.c - Hybrid DirectInput proxy for Ground Control II
 *
 * Fixes wireless USB device crash by stubbing EnumDevicesA (avoids HID
 * enumeration crash) and GetDeviceInfo (avoids size mismatch crash).
 * All other calls forward to the real dinput.dll for working input.
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <stdarg.h>
#include <string.h>

/* ========================================================================
 * Constants and GUIDs
 * ======================================================================== */

#define DI_OK                   S_OK
#define DIERR_INVALIDPARAM      E_INVALIDARG
#define DIERR_NOTFOUND          0x80070002
#define DIERR_UNSUPPORTED       E_NOTIMPL

#define DIDEVTYPE_MOUSE         2
#define DIDEVTYPE_KEYBOARD      3
#define MYDEVTYPE_KEYBOARD      1
#define MYDEVTYPE_MOUSE         2

#define DIENUM_CONTINUE         1
#define DIENUM_STOP             0

static const GUID GUID_SysMouse    = {0x6F1D2B60,0xD5A0,0x11CF,{0xBF,0xC7,0x44,0x45,0x53,0x54,0x00,0x00}};
static const GUID GUID_SysKeyboard = {0x6F1D2B61,0xD5A0,0x11CF,{0xBF,0xC7,0x44,0x45,0x53,0x54,0x00,0x00}};

/* ========================================================================
 * Structures
 * ======================================================================== */

typedef struct DIDEVICEINSTANCEA_DI5 {
    DWORD dwSize;
    GUID guidInstance;
    GUID guidProduct;
    DWORD dwDevType;
    char tszInstanceName[260];
    char tszProductName[260];
    GUID guidFFDriver;
} DIDEVICEINSTANCEA_DI5;

typedef struct DIDEVICEINSTANCEA {
    DWORD dwSize;
    GUID guidInstance;
    GUID guidProduct;
    DWORD dwDevType;
    char tszInstanceName[260];
    char tszProductName[260];
    GUID guidFFDriver;
    WORD wUsagePage;
    WORD wUsage;
} DIDEVICEINSTANCEA;

typedef struct DIDEVCAPS {
    DWORD dwSize;
    DWORD dwFlags;
    DWORD dwDevType;
    DWORD dwAxes;
    DWORD dwButtons;
    DWORD dwPOVs;
    DWORD dwFFSamplePeriod;
    DWORD dwFFMinTimeResolution;
    DWORD dwFirmwareRevision;
    DWORD dwHardwareRevision;
    DWORD dwFFDriverVersion;
} DIDEVCAPS;

typedef struct DIOBJECTDATAFORMAT {
    const GUID *pguid;
    DWORD dwOfs;
    DWORD dwType;
    DWORD dwFlags;
} DIOBJECTDATAFORMAT;

typedef struct DIDATAFORMAT {
    DWORD dwSize;
    DWORD dwObjSize;
    DWORD dwFlags;
    DWORD dwDataSize;
    DWORD dwNumObjs;
    DIOBJECTDATAFORMAT *rgodf;
} DIDATAFORMAT;

typedef struct DIPROPHEADER {
    DWORD dwSize;
    DWORD dwHeaderSize;
    DWORD dwObj;
    DWORD dwHow;
} DIPROPHEADER;

typedef BOOL (CALLBACK *LPDIENUMDEVICESCALLBACKA)(const DIDEVICEINSTANCEA*, void*);

typedef struct MyDirectInputDevice {
    void *lpVtbl;
    LONG refCount;
    int deviceType;
    void *pReal;
} MyDirectInputDevice;

typedef struct MyDirectInput {
    void *lpVtbl;
    LONG refCount;
    HINSTANCE hinst;
    DWORD version;
    void *pReal;
} MyDirectInput;

/* ========================================================================
 * Debug Logging (disabled with -DDINPUT_NO_LOGGING)
 * ======================================================================== */

#ifdef DINPUT_NO_LOGGING

#define LogWrite(msg)       ((void)0)
#define LogPrintf(fmt, ...) ((void)0)
static int g_sessionId = 0;
static int g_pollCount = 0;

#else

static HANDLE g_hLog = INVALID_HANDLE_VALUE;
static int g_sessionId = 0;
static int g_pollCount = 0;

static void LogWrite(const char *msg) {
    if (g_hLog == INVALID_HANDLE_VALUE) {
        char path[MAX_PATH];
        char *lastSlash;
        GetModuleFileNameA(NULL, path, MAX_PATH);
        lastSlash = strrchr(path, '\\');
        if (lastSlash) strcpy(lastSlash + 1, "dinput_debug.log");
        else strcpy(path, "dinput_debug.log");
        g_hLog = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ,
                             NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (g_hLog != INVALID_HANDLE_VALUE)
            SetFilePointer(g_hLog, 0, NULL, FILE_END);
    }
    if (g_hLog != INVALID_HANDLE_VALUE) {
        DWORD written;
        WriteFile(g_hLog, msg, (DWORD)strlen(msg), &written, NULL);
        FlushFileBuffers(g_hLog);
    }
}

static void LogPrintf(const char *fmt, ...) {
    char buf[512];
    va_list args;
    va_start(args, fmt);
    wvsprintfA(buf, fmt, args);
    va_end(args);
    LogWrite(buf);
}

#endif

/* ========================================================================
 * Real DLL Proxy Infrastructure
 * ======================================================================== */

static HMODULE g_hRealDInput = NULL;
static BOOL g_loadAttempted = FALSE;

typedef HRESULT (WINAPI *PFN_DirectInputCreateA)(HINSTANCE, DWORD, void**, void*);
static PFN_DirectInputCreateA g_pfnDirectInputCreateA = NULL;

static BOOL LoadRealDInput(void) {
    char path[MAX_PATH];
    if (g_loadAttempted) return (g_hRealDInput != NULL);
    g_loadAttempted = TRUE;

    GetSystemDirectoryA(path, MAX_PATH);
    lstrcatA(path, "\\dinput.dll");

    LogPrintf("=== Loading real dinput.dll from: %s ===\r\n", path);
    g_hRealDInput = LoadLibraryA(path);

    if (g_hRealDInput) {
        LogPrintf("  Real DLL loaded at %p\r\n", g_hRealDInput);
        g_pfnDirectInputCreateA = (PFN_DirectInputCreateA)
            GetProcAddress(g_hRealDInput, "DirectInputCreateA");
        LogPrintf("  DirectInputCreateA = %p\r\n", g_pfnDirectInputCreateA);
        return TRUE;
    }
    LogPrintf("  FAILED to load! error=%u\r\n", GetLastError());
    return FALSE;
}

static ULONG ReleaseReal(void *pReal) {
    typedef ULONG (WINAPI *ReleaseFn)(void*);
    void **vtbl;
    if (!pReal) return 0;
    vtbl = *(void***)pReal;
    return ((ReleaseFn)vtbl[2])(pReal);
}

static BOOL GuidEqual(const GUID *a, const GUID *b) {
    return memcmp(a, b, sizeof(GUID)) == 0;
}

/* ========================================================================
 * IDirectInputDevice - Forward Declarations
 * ======================================================================== */

static HRESULT WINAPI Device_QueryInterface(MyDirectInputDevice*, REFIID, void**);
static ULONG WINAPI Device_AddRef(MyDirectInputDevice*);
static ULONG WINAPI Device_Release(MyDirectInputDevice*);
static HRESULT WINAPI Device_GetCapabilities(MyDirectInputDevice*, DIDEVCAPS*);
static HRESULT WINAPI Device_EnumObjects(MyDirectInputDevice*, void*, void*, DWORD);
static HRESULT WINAPI Device_GetProperty(MyDirectInputDevice*, REFGUID, DIPROPHEADER*);
static HRESULT WINAPI Device_SetProperty(MyDirectInputDevice*, REFGUID, const DIPROPHEADER*);
static HRESULT WINAPI Device_Acquire(MyDirectInputDevice*);
static HRESULT WINAPI Device_Unacquire(MyDirectInputDevice*);
static HRESULT WINAPI Device_GetDeviceState(MyDirectInputDevice*, DWORD, void*);
static HRESULT WINAPI Device_GetDeviceData(MyDirectInputDevice*, DWORD, void*, DWORD*, DWORD);
static HRESULT WINAPI Device_SetDataFormat(MyDirectInputDevice*, const DIDATAFORMAT*);
static HRESULT WINAPI Device_SetEventNotification(MyDirectInputDevice*, HANDLE);
static HRESULT WINAPI Device_SetCooperativeLevel(MyDirectInputDevice*, HWND, DWORD);
static HRESULT WINAPI Device_GetObjectInfo(MyDirectInputDevice*, void*, DWORD, DWORD);
static HRESULT WINAPI Device_GetDeviceInfo(MyDirectInputDevice*, void*);
static HRESULT WINAPI Device_RunControlPanel(MyDirectInputDevice*, HWND, DWORD);
static HRESULT WINAPI Device_Initialize(MyDirectInputDevice*, HINSTANCE, DWORD, REFGUID);
static HRESULT WINAPI Device_Poll(MyDirectInputDevice*);
static HRESULT WINAPI Device_SendDeviceData(MyDirectInputDevice*, DWORD, void*, DWORD*, DWORD);
static HRESULT WINAPI Device_Stub(void) { return DIERR_UNSUPPORTED; }

/* ========================================================================
 * IDirectInputDevice - VTable
 * ======================================================================== */

static void *g_DeviceVtbl[] = {
    Device_QueryInterface,      /* 0 */
    Device_AddRef,              /* 1 */
    Device_Release,             /* 2 */
    Device_GetCapabilities,     /* 3 */
    Device_EnumObjects,         /* 4 */
    Device_GetProperty,         /* 5 */
    Device_SetProperty,         /* 6 */
    Device_Acquire,             /* 7 */
    Device_Unacquire,           /* 8 */
    Device_GetDeviceState,      /* 9 */
    Device_GetDeviceData,       /* 10 */
    Device_SetDataFormat,       /* 11 */
    Device_SetEventNotification,/* 12 */
    Device_SetCooperativeLevel, /* 13 */
    Device_GetObjectInfo,       /* 14 */
    Device_GetDeviceInfo,       /* 15 */
    Device_RunControlPanel,     /* 16 */
    Device_Initialize,          /* 17 */
    Device_Stub,                /* 18: CreateEffect */
    Device_Stub,                /* 19: EnumEffects */
    Device_Stub,                /* 20: GetEffectInfo */
    Device_Stub,                /* 21: GetForceFeedbackState */
    Device_Stub,                /* 22: SendForceFeedbackCommand */
    Device_Stub,                /* 23: EnumCreatedEffectObjects */
    Device_Stub,                /* 24: Escape */
    Device_Poll,                /* 25 */
    Device_SendDeviceData,      /* 26 */
};

/* ========================================================================
 * IDirectInputDevice - Forwarding Functions (call real device)
 * ======================================================================== */

static HRESULT WINAPI Device_GetCapabilities(MyDirectInputDevice *This, DIDEVCAPS *caps) {
    if (This->pReal) {
        typedef HRESULT (WINAPI *Fn)(void*, DIDEVCAPS*);
        void **vtbl = *(void***)This->pReal;
        return ((Fn)vtbl[3])(This->pReal, caps);
    }
    return DIERR_INVALIDPARAM;
}

static HRESULT WINAPI Device_SetProperty(MyDirectInputDevice *This, REFGUID rguid, const DIPROPHEADER *pdiph) {
    LogPrintf("IDirectInputDevice::SetProperty(this=%p, propId=0x%X)\r\n", This, (DWORD)(DWORD_PTR)rguid);
    if (This->pReal) {
        typedef HRESULT (WINAPI *Fn)(void*, REFGUID, const DIPROPHEADER*);
        void **vtbl = *(void***)This->pReal;
        return ((Fn)vtbl[6])(This->pReal, rguid, pdiph);
    }
    return DI_OK;
}

static HRESULT WINAPI Device_Acquire(MyDirectInputDevice *This) {
    LogPrintf("IDirectInputDevice::Acquire(this=%p)\r\n", This);
    if (This->pReal) {
        typedef HRESULT (WINAPI *Fn)(void*);
        void **vtbl = *(void***)This->pReal;
        return ((Fn)vtbl[7])(This->pReal);
    }
    return DI_OK;
}

static HRESULT WINAPI Device_Unacquire(MyDirectInputDevice *This) {
    if (This->pReal) {
        typedef HRESULT (WINAPI *Fn)(void*);
        void **vtbl = *(void***)This->pReal;
        return ((Fn)vtbl[8])(This->pReal);
    }
    return DI_OK;
}

static HRESULT WINAPI Device_GetDeviceState(MyDirectInputDevice *This, DWORD cbData, void *lpvData) {
    if (This->pReal) {
        typedef HRESULT (WINAPI *Fn)(void*, DWORD, void*);
        void **vtbl = *(void***)This->pReal;
        return ((Fn)vtbl[9])(This->pReal, cbData, lpvData);
    }
    return DI_OK;
}

static HRESULT WINAPI Device_GetDeviceData(MyDirectInputDevice *This, DWORD cbData, void *data, DWORD *pNum, DWORD flags) {
    if (This->pReal) {
        typedef HRESULT (WINAPI *Fn)(void*, DWORD, void*, DWORD*, DWORD);
        void **vtbl = *(void***)This->pReal;
        return ((Fn)vtbl[10])(This->pReal, cbData, data, pNum, flags);
    }
    if (pNum) *pNum = 0;
    return DI_OK;
}

static HRESULT WINAPI Device_SetDataFormat(MyDirectInputDevice *This, const DIDATAFORMAT *df) {
    LogPrintf("IDirectInputDevice::SetDataFormat(this=%p, dataSize=%u)\r\n", This, df ? df->dwDataSize : 0);
    if (This->pReal) {
        typedef HRESULT (WINAPI *Fn)(void*, const DIDATAFORMAT*);
        void **vtbl = *(void***)This->pReal;
        return ((Fn)vtbl[11])(This->pReal, df);
    }
    return DI_OK;
}

static HRESULT WINAPI Device_SetCooperativeLevel(MyDirectInputDevice *This, HWND hwnd, DWORD dwFlags) {
    LogPrintf("IDirectInputDevice::SetCooperativeLevel(this=%p, hwnd=%p, flags=0x%X)\r\n", This, hwnd, dwFlags);
    if (This->pReal) {
        typedef HRESULT (WINAPI *Fn)(void*, HWND, DWORD);
        void **vtbl = *(void***)This->pReal;
        return ((Fn)vtbl[13])(This->pReal, hwnd, dwFlags);
    }
    return DI_OK;
}

static HRESULT WINAPI Device_GetObjectInfo(MyDirectInputDevice *This, void *info, DWORD dwObj, DWORD dwHow) {
    if (This->pReal) {
        typedef HRESULT (WINAPI *Fn)(void*, void*, DWORD, DWORD);
        void **vtbl = *(void***)This->pReal;
        return ((Fn)vtbl[14])(This->pReal, info, dwObj, dwHow);
    }
    return DIERR_INVALIDPARAM;
}

static HRESULT WINAPI Device_Poll(MyDirectInputDevice *This) {
    g_pollCount++;
    if (g_pollCount <= 5 || (g_pollCount % 10000) == 0)
        LogPrintf("IDirectInputDevice::Poll(this=%p, devType=%d) [count=%d]\r\n", This, This->deviceType, g_pollCount);
    if (This->pReal) {
        typedef HRESULT (WINAPI *Fn)(void*);
        void **vtbl = *(void***)This->pReal;
        return ((Fn)vtbl[25])(This->pReal);
    }
    return DI_OK;
}

/* ========================================================================
 * IDirectInputDevice - Stubbed Functions (MUST NOT forward to real device)
 * ======================================================================== */

/*
 * GetDeviceInfo - MUST BE STUBBED
 *
 * Forwarding to real device causes access violation at 0x00000114.
 * The game passes dwSize=1100 which confuses the real device's response.
 * We return minimal fake device info that satisfies detection.
 */
static HRESULT WINAPI Device_GetDeviceInfo(MyDirectInputDevice *This, void *info) {
    DIDEVICEINSTANCEA *inst = (DIDEVICEINSTANCEA*)info;
    if (!info) return DIERR_INVALIDPARAM;

    if (inst->dwSize >= sizeof(DIDEVICEINSTANCEA_DI5)) {
        if (This->deviceType == MYDEVTYPE_KEYBOARD) {
            inst->guidInstance = GUID_SysKeyboard;
            inst->guidProduct = GUID_SysKeyboard;
            inst->dwDevType = 0x00010303;
            strcpy(inst->tszInstanceName, "Keyboard");
            strcpy(inst->tszProductName, "Keyboard");
        } else {
            inst->guidInstance = GUID_SysMouse;
            inst->guidProduct = GUID_SysMouse;
            inst->dwDevType = 0x00010102;
            strcpy(inst->tszInstanceName, "Mouse");
            strcpy(inst->tszProductName, "Mouse");
        }
        ZeroMemory(&inst->guidFFDriver, sizeof(GUID));
    }
    return DI_OK;
}

/* ========================================================================
 * IDirectInputDevice - Minimal Stubs (never called by game)
 * ======================================================================== */

static HRESULT WINAPI Device_QueryInterface(MyDirectInputDevice *This, REFIID riid, void **ppv) {
    (void)riid;
    if (!ppv) return E_POINTER;
    *ppv = This;
    Device_AddRef(This);
    return S_OK;
}

static ULONG WINAPI Device_AddRef(MyDirectInputDevice *This) {
    return InterlockedIncrement(&This->refCount);
}

static ULONG WINAPI Device_Release(MyDirectInputDevice *This) {
    LONG ref = InterlockedDecrement(&This->refCount);
    if (ref == 0) {
        if (This->pReal) ReleaseReal(This->pReal);
        HeapFree(GetProcessHeap(), 0, This);
    }
    return ref;
}

static HRESULT WINAPI Device_EnumObjects(MyDirectInputDevice *This, void *cb, void *ctx, DWORD flags) {
    (void)This; (void)cb; (void)ctx; (void)flags;
    return DI_OK;
}

static HRESULT WINAPI Device_GetProperty(MyDirectInputDevice *This, REFGUID rguid, DIPROPHEADER *pdiph) {
    (void)This; (void)rguid; (void)pdiph;
    return DI_OK;
}

static HRESULT WINAPI Device_SetEventNotification(MyDirectInputDevice *This, HANDLE hEvent) {
    (void)This; (void)hEvent;
    return DI_OK;
}

static HRESULT WINAPI Device_RunControlPanel(MyDirectInputDevice *This, HWND hwnd, DWORD dwFlags) {
    (void)This; (void)hwnd; (void)dwFlags;
    return DI_OK;
}

static HRESULT WINAPI Device_Initialize(MyDirectInputDevice *This, HINSTANCE hinst, DWORD dwVersion, REFGUID rguid) {
    (void)This; (void)hinst; (void)dwVersion; (void)rguid;
    return DI_OK;
}

static HRESULT WINAPI Device_SendDeviceData(MyDirectInputDevice *This, DWORD cbData, void *data, DWORD *pNum, DWORD flags) {
    (void)This; (void)cbData; (void)data; (void)pNum; (void)flags;
    return DIERR_UNSUPPORTED;
}

/* ========================================================================
 * IDirectInputDevice - Factory
 * ======================================================================== */

static MyDirectInputDevice* CreateDevice(int deviceType, void *pReal) {
    MyDirectInputDevice *dev = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*dev));
    if (!dev) return NULL;
    dev->lpVtbl = g_DeviceVtbl;
    dev->refCount = 2;  /* Start at 2: game calls Release in enum callback */
    dev->deviceType = deviceType;
    dev->pReal = pReal;
    LogPrintf("  CreateDevice: %s at %p (pReal=%p)\r\n",
              deviceType == MYDEVTYPE_KEYBOARD ? "keyboard" : "mouse", dev, pReal);
    return dev;
}

/* ========================================================================
 * IDirectInput - Forward Declarations
 * ======================================================================== */

static HRESULT WINAPI DI_QueryInterface(MyDirectInput*, REFIID, void**);
static ULONG WINAPI DI_AddRef(MyDirectInput*);
static ULONG WINAPI DI_Release(MyDirectInput*);
static HRESULT WINAPI DI_CreateDevice(MyDirectInput*, REFGUID, void**, void*);
static HRESULT WINAPI DI_EnumDevicesA(MyDirectInput*, DWORD, LPDIENUMDEVICESCALLBACKA, void*, DWORD);
static HRESULT WINAPI DI_GetDeviceStatus(MyDirectInput*, REFGUID);
static HRESULT WINAPI DI_RunControlPanel(MyDirectInput*, HWND, DWORD);
static HRESULT WINAPI DI_Initialize(MyDirectInput*, HINSTANCE, DWORD);
static HRESULT WINAPI DI_FindDevice(MyDirectInput*, REFGUID, void*, GUID*);
static HRESULT WINAPI DI_CreateDeviceEx(MyDirectInput*, REFGUID, REFIID, void**, void*);

/* ========================================================================
 * IDirectInput - VTable
 * ======================================================================== */

static void *g_DirectInputVtbl[] = {
    DI_QueryInterface,      /* 0 */
    DI_AddRef,              /* 1 */
    DI_Release,             /* 2 */
    DI_CreateDevice,        /* 3 */
    DI_EnumDevicesA,        /* 4 */
    DI_GetDeviceStatus,     /* 5 */
    DI_RunControlPanel,     /* 6 */
    DI_Initialize,          /* 7 */
    DI_FindDevice,          /* 8: IDirectInput2 */
    DI_CreateDeviceEx,      /* 9: IDirectInput7 */
};

/* ========================================================================
 * IDirectInput - Forwarding Functions (call real DirectInput)
 * ======================================================================== */

static HRESULT WINAPI DI_CreateDevice(MyDirectInput *This, REFGUID rguid, void **ppDevice, void *pUnk) {
    void *pRealDevice = NULL;
    int devType = 0;

    LogPrintf("IDirectInput::CreateDevice(guid={%08X-...})\r\n", rguid ? rguid->Data1 : 0);
    if (!ppDevice) return DIERR_INVALIDPARAM;

    if (GuidEqual(rguid, &GUID_SysKeyboard)) devType = MYDEVTYPE_KEYBOARD;
    else if (GuidEqual(rguid, &GUID_SysMouse)) devType = MYDEVTYPE_MOUSE;
    else { *ppDevice = NULL; return DIERR_NOTFOUND; }

    if (This->pReal) {
        typedef HRESULT (WINAPI *Fn)(void*, REFGUID, void**, void*);
        void **vtbl = *(void***)This->pReal;
        HRESULT hr = ((Fn)vtbl[3])(This->pReal, rguid, &pRealDevice, pUnk);
        if (FAILED(hr)) pRealDevice = NULL;
    }

    *ppDevice = CreateDevice(devType, pRealDevice);
    return *ppDevice ? DI_OK : E_OUTOFMEMORY;
}

static HRESULT WINAPI DI_CreateDeviceEx(MyDirectInput *This, REFGUID rguid, REFIID riid, void **ppDevice, void *pUnk) {
    (void)riid;
    return DI_CreateDevice(This, rguid, ppDevice, pUnk);
}

/* ========================================================================
 * IDirectInput - Stubbed Functions (MUST NOT forward to real device)
 * ======================================================================== */

/*
 * EnumDevicesA - MUST BE STUBBED (core of the wireless device crash fix)
 *
 * The real dinput.dll's EnumDevicesA performs HID device enumeration which
 * crashes on certain wireless USB configurations (CHid_InitAxisC... at
 * offset 0x12941). We return fake keyboard/mouse entries instead.
 */
static HRESULT WINAPI DI_EnumDevicesA(MyDirectInput *This, DWORD dwDevType, LPDIENUMDEVICESCALLBACKA cb, void *ctx, DWORD dwFlags) {
    DIDEVICEINSTANCEA inst;
    DWORD instSize = sizeof(DIDEVICEINSTANCEA_DI5);
    (void)This; (void)dwFlags;

    LogPrintf("IDirectInput::EnumDevicesA(devType=%u, flags=0x%X)\r\n", dwDevType, dwFlags);
    if (!cb) return DIERR_INVALIDPARAM;

    /* Enumerate keyboard */
    if (dwDevType == 0 || (dwDevType & 0xFF) == DIDEVTYPE_KEYBOARD) {
        ZeroMemory(&inst, sizeof(inst));
        inst.dwSize = instSize;
        inst.guidInstance = GUID_SysKeyboard;
        inst.guidProduct = GUID_SysKeyboard;
        inst.dwDevType = 0x00010303;
        strcpy(inst.tszInstanceName, "Keyboard");
        strcpy(inst.tszProductName, "Standard 101/102-Key or Microsoft Natural PS/2 Keyboard");
        LogPrintf("  Enumerating Keyboard...\r\n");
        if (cb(&inst, ctx) == DIENUM_STOP) return DI_OK;
    }

    /* Enumerate mouse */
    if (dwDevType == 0 || (dwDevType & 0xFF) == DIDEVTYPE_MOUSE) {
        ZeroMemory(&inst, sizeof(inst));
        inst.dwSize = instSize;
        inst.guidInstance = GUID_SysMouse;
        inst.guidProduct = GUID_SysMouse;
        inst.dwDevType = 0x00010102;
        strcpy(inst.tszInstanceName, "Mouse");
        strcpy(inst.tszProductName, "HID-compliant mouse");
        LogPrintf("  Enumerating Mouse...\r\n");
        if (cb(&inst, ctx) == DIENUM_STOP) return DI_OK;
    }

    return DI_OK;
}

/* ========================================================================
 * IDirectInput - Minimal Stubs (never called by game)
 * ======================================================================== */

static HRESULT WINAPI DI_QueryInterface(MyDirectInput *This, REFIID riid, void **ppv) {
    (void)riid;
    if (!ppv) return E_POINTER;
    *ppv = This;
    DI_AddRef(This);
    return S_OK;
}

static ULONG WINAPI DI_AddRef(MyDirectInput *This) {
    return InterlockedIncrement(&This->refCount);
}

static ULONG WINAPI DI_Release(MyDirectInput *This) {
    LONG ref = InterlockedDecrement(&This->refCount);
    if (ref == 0) {
        if (This->pReal) ReleaseReal(This->pReal);
        HeapFree(GetProcessHeap(), 0, This);
    }
    return ref;
}

static HRESULT WINAPI DI_GetDeviceStatus(MyDirectInput *This, REFGUID rguid) {
    (void)This;
    if (GuidEqual(rguid, &GUID_SysKeyboard) || GuidEqual(rguid, &GUID_SysMouse)) return DI_OK;
    return DIERR_NOTFOUND;
}

static HRESULT WINAPI DI_RunControlPanel(MyDirectInput *This, HWND hwnd, DWORD dwFlags) {
    (void)This; (void)hwnd; (void)dwFlags;
    return DI_OK;
}

static HRESULT WINAPI DI_Initialize(MyDirectInput *This, HINSTANCE hinst, DWORD dwVersion) {
    (void)This; (void)hinst; (void)dwVersion;
    return DI_OK;
}

static HRESULT WINAPI DI_FindDevice(MyDirectInput *This, REFGUID rguidClass, void *name, GUID *pguidInstance) {
    (void)This; (void)rguidClass; (void)name; (void)pguidInstance;
    return DIERR_NOTFOUND;
}

/* ========================================================================
 * IDirectInput - Factory
 * ======================================================================== */

static MyDirectInput* CreateDirectInput(HINSTANCE hinst, DWORD version, void *pReal) {
    MyDirectInput *di = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*di));
    if (!di) return NULL;
    di->lpVtbl = g_DirectInputVtbl;
    di->refCount = 1;
    di->hinst = hinst;
    di->version = version;
    di->pReal = pReal;
    return di;
}

/* ========================================================================
 * Exported Functions
 * ======================================================================== */

__declspec(dllexport) HRESULT WINAPI DirectInputCreateA(HINSTANCE hinst, DWORD dwVersion, void **ppDI, void *pUnkOuter) {
    void *pRealDI = NULL;

    g_sessionId++;
    LogPrintf("\r\n=== DirectInput SESSION %d ===\r\n", g_sessionId);
    LogPrintf("DirectInputCreateA(hinst=%p, version=0x%08X)\r\n", hinst, dwVersion);

    LoadRealDInput();
    if (!ppDI) return DIERR_INVALIDPARAM;

    if (g_pfnDirectInputCreateA) {
        HRESULT hr = g_pfnDirectInputCreateA(hinst, dwVersion, &pRealDI, pUnkOuter);
        LogPrintf("  Real DirectInputCreateA -> %p (hr=0x%08X)\r\n", pRealDI, hr);
        if (FAILED(hr)) pRealDI = NULL;
    }

    *ppDI = CreateDirectInput(hinst, dwVersion, pRealDI);
    LogPrintf("  Wrapper -> %p (pReal=%p)\r\n", *ppDI, pRealDI);
    return *ppDI ? DI_OK : E_OUTOFMEMORY;
}

__declspec(dllexport) HRESULT WINAPI DirectInputCreateW(HINSTANCE hinst, DWORD dwVersion, void **ppDI, void *pUnkOuter) {
    return DirectInputCreateA(hinst, dwVersion, ppDI, pUnkOuter);
}

__declspec(dllexport) HRESULT WINAPI DirectInputCreateEx(HINSTANCE hinst, DWORD dwVersion, REFIID riid, void **ppvOut, void *pUnkOuter) {
    (void)riid;
    return DirectInputCreateA(hinst, dwVersion, ppvOut, pUnkOuter);
}

__declspec(dllexport) HRESULT WINAPI Stub_DllCanUnloadNow(void) { return S_FALSE; }
__declspec(dllexport) HRESULT WINAPI Stub_DllGetClassObject(void *a, void *b, void **c) { (void)a; (void)b; if(c)*c=0; return 0x80040111; }
__declspec(dllexport) HRESULT WINAPI Stub_DllRegisterServer(void) { return S_OK; }
__declspec(dllexport) HRESULT WINAPI Stub_DllUnregisterServer(void) { return S_OK; }

/* ========================================================================
 * DLL Entry Point
 * ======================================================================== */

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    (void)lpvReserved;
    if (fdwReason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinstDLL);
        LogWrite("=== DINPUT.DLL loaded ===\r\n");
    }
#ifndef DINPUT_NO_LOGGING
    else if (fdwReason == DLL_PROCESS_DETACH) {
        if (g_hLog != INVALID_HANDLE_VALUE) {
            CloseHandle(g_hLog);
            g_hLog = INVALID_HANDLE_VALUE;
        }
    }
#endif
    return TRUE;
}
