#include "win/nv_profile.h"

#include <windows.h>

#include <cstring>
#include <cwchar>

#pragma warning(push, 0)
#include <nvapi.h>
#include <nvapi_interface.h>  // name -> id table; included in this file only (it defines the array)
#include <NvApiDriverSettings.h>
#pragma warning(pop)

#include "core/log.h"

namespace td::win {

namespace {

constexpr wchar_t kExe[] = L"ScreenManager.exe";
constexpr wchar_t kProfile[] = L"ScreenManager";

void copy_ustr(NvAPI_UnicodeString dst, const wchar_t* src) {
    static_assert(sizeof(NvU16) == sizeof(wchar_t));
    std::memset(dst, 0, sizeof(NvAPI_UnicodeString));
    wcsncpy_s(reinterpret_cast<wchar_t*>(dst), NVAPI_UNICODE_STRING_MAX, src, _TRUNCATE);
}

bool same_ustr(const NvAPI_UnicodeString a, const wchar_t* b) {
    return _wcsicmp(reinterpret_cast<const wchar_t*>(a), b) == 0;
}

// nvapi64.dll entry points, resolved by id (see nvapi_interface.h)
struct Api {
    HMODULE dll = nullptr;
    decltype(&NvAPI_Initialize) Initialize = nullptr;
    decltype(&NvAPI_GetErrorMessage) GetErrorMessage = nullptr;
    decltype(&NvAPI_DRS_CreateSession) CreateSession = nullptr;
    decltype(&NvAPI_DRS_DestroySession) DestroySession = nullptr;
    decltype(&NvAPI_DRS_LoadSettings) LoadSettings = nullptr;
    decltype(&NvAPI_DRS_SaveSettings) SaveSettings = nullptr;
    decltype(&NvAPI_DRS_FindApplicationByName) FindApplicationByName = nullptr;
    decltype(&NvAPI_DRS_FindProfileByName) FindProfileByName = nullptr;
    decltype(&NvAPI_DRS_CreateProfile) CreateProfile = nullptr;
    decltype(&NvAPI_DRS_DeleteProfile) DeleteProfile = nullptr;
    decltype(&NvAPI_DRS_GetProfileInfo) GetProfileInfo = nullptr;
    decltype(&NvAPI_DRS_CreateApplication) CreateApplication = nullptr;
    decltype(&NvAPI_DRS_GetSetting) GetSetting = nullptr;
    decltype(&NvAPI_DRS_SetSetting) SetSetting = nullptr;
    decltype(&NvAPI_DRS_DeleteProfileSetting) DeleteProfileSetting = nullptr;

    std::string err(NvAPI_Status st) const {
        NvAPI_ShortString s{};
        if (GetErrorMessage && GetErrorMessage(st, s) == NVAPI_OK) return s;
        return "NvAPI status " + std::to_string(int(st));
    }
};

template <class F>
bool resolve(void* (*query)(unsigned), const char* name, F& out) {
    for (const auto& e : nvapi_interface_table) {
        if (std::strcmp(e.func, name) == 0) {
            out = reinterpret_cast<F>(query(e.id));
            return out != nullptr;
        }
    }
    return false;
}

bool load(Api& a, std::string* why) {
    a.dll = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!a.dll) {
        if (why) *why = "nvapi64.dll not found (no NVIDIA driver)";
        return false;
    }
    auto query = reinterpret_cast<void* (*)(unsigned)>(GetProcAddress(a.dll, "nvapi_QueryInterface"));
    bool ok = query && resolve(query, "NvAPI_Initialize", a.Initialize) &&
              resolve(query, "NvAPI_DRS_CreateSession", a.CreateSession) &&
              resolve(query, "NvAPI_DRS_DestroySession", a.DestroySession) &&
              resolve(query, "NvAPI_DRS_LoadSettings", a.LoadSettings) &&
              resolve(query, "NvAPI_DRS_SaveSettings", a.SaveSettings) &&
              resolve(query, "NvAPI_DRS_FindApplicationByName", a.FindApplicationByName) &&
              resolve(query, "NvAPI_DRS_FindProfileByName", a.FindProfileByName) &&
              resolve(query, "NvAPI_DRS_CreateProfile", a.CreateProfile) &&
              resolve(query, "NvAPI_DRS_DeleteProfile", a.DeleteProfile) &&
              resolve(query, "NvAPI_DRS_GetProfileInfo", a.GetProfileInfo) &&
              resolve(query, "NvAPI_DRS_CreateApplication", a.CreateApplication) &&
              resolve(query, "NvAPI_DRS_GetSetting", a.GetSetting) &&
              resolve(query, "NvAPI_DRS_SetSetting", a.SetSetting) &&
              resolve(query, "NvAPI_DRS_DeleteProfileSetting", a.DeleteProfileSetting);
    if (query) resolve(query, "NvAPI_GetErrorMessage", a.GetErrorMessage);
    if (!ok) {
        if (why) *why = "nvapi64.dll: DRS functions unavailable";
        return false;
    }
    NvAPI_Status st = a.Initialize();
    if (st != NVAPI_OK) {
        if (why) *why = "NvAPI_Initialize: " + a.err(st);
        return false;
    }
    return true;
}

// Session with the driver settings loaded; destroyed on scope exit.
struct Session {
    const Api& a;
    NvDRSSessionHandle h = nullptr;
    explicit Session(const Api& api) : a(api) {}
    ~Session() {
        if (h) a.DestroySession(h);
    }
    bool open(std::string* why) {
        NvAPI_Status st = a.CreateSession(&h);
        if (st == NVAPI_OK) st = a.LoadSettings(h);
        if (st != NVAPI_OK && why) *why = "DRS session: " + a.err(st);
        return st == NVAPI_OK;
    }
};

// Profile ScreenManager.exe belongs to, or null.
NvDRSProfileHandle find_app_profile(const Api& a, NvDRSSessionHandle s) {
    NvAPI_UnicodeString name;
    copy_ustr(name, kExe);
    NVDRS_APPLICATION app{};
    app.version = NVDRS_APPLICATION_VER;
    NvDRSProfileHandle p = nullptr;
    return a.FindApplicationByName(s, name, &p, &app) == NVAPI_OK ? p : nullptr;
}

bool prefers_max(const Api& a, NvDRSSessionHandle s, NvDRSProfileHandle p) {
    NVDRS_SETTING set{};
    set.version = NVDRS_SETTING_VER;
    return a.GetSetting(s, p, PREFERRED_PSTATE_ID, &set) == NVAPI_OK &&
           set.settingLocation == NVDRS_CURRENT_PROFILE_LOCATION && set.u32CurrentValue == PREFERRED_PSTATE_PREFER_MAX;
}

bool is_our_profile(const Api& a, NvDRSSessionHandle s, NvDRSProfileHandle p) {
    NVDRS_PROFILE info{};
    info.version = NVDRS_PROFILE_VER;
    return a.GetProfileInfo(s, p, &info) == NVAPI_OK && same_ustr(info.profileName, kProfile);
}

}  // namespace

NvProfileState nv_profile_state(std::string* why) {
    Api a;
    if (!load(a, why)) return NvProfileState::NoNvidia;
    Session s(a);
    if (!s.open(why)) return NvProfileState::Off;
    NvDRSProfileHandle p = find_app_profile(a, s.h);
    return p && prefers_max(a, s.h, p) ? NvProfileState::On : NvProfileState::Off;
}

bool nv_profile_set(bool on, std::string* why) {
    Api a;
    std::string load_why;
    if (!load(a, &load_why)) {
        if (!on) return true;  // nothing to undo
        if (why) *why = load_why;
        return false;
    }
    Session s(a);
    if (!s.open(why)) return false;
    NvDRSProfileHandle p = find_app_profile(a, s.h);
    NvAPI_Status st = NVAPI_OK;
    if (on) {
        if (p && prefers_max(a, s.h, p)) return true;
        if (!p) {
            NvAPI_UnicodeString pname;
            copy_ustr(pname, kProfile);
            if (a.FindProfileByName(s.h, pname, &p) != NVAPI_OK) {
                NVDRS_PROFILE prof{};
                prof.version = NVDRS_PROFILE_VER;
                copy_ustr(prof.profileName, kProfile);
                st = a.CreateProfile(s.h, &prof, &p);
                if (st != NVAPI_OK) {
                    if (why) *why = "CreateProfile: " + a.err(st);
                    return false;
                }
            }
            NVDRS_APPLICATION app{};
            app.version = NVDRS_APPLICATION_VER;
            copy_ustr(app.appName, kExe);
            copy_ustr(app.userFriendlyName, L"ScreenManager");
            st = a.CreateApplication(s.h, p, &app);
            if (st != NVAPI_OK) {
                if (why) *why = "CreateApplication: " + a.err(st);
                return false;
            }
        }
        NVDRS_SETTING set{};
        set.version = NVDRS_SETTING_VER;
        set.settingId = PREFERRED_PSTATE_ID;
        set.settingType = NVDRS_DWORD_TYPE;
        set.u32CurrentValue = PREFERRED_PSTATE_PREFER_MAX;
        st = a.SetSetting(s.h, p, &set);
        if (st != NVAPI_OK) {
            if (why) *why = "SetSetting: " + a.err(st);
            return false;
        }
    } else {
        if (!p) return true;
        if (is_our_profile(a, s.h, p)) {
            st = a.DeleteProfile(s.h, p);
            if (st != NVAPI_OK) {
                if (why) *why = "DeleteProfile: " + a.err(st);
                return false;
            }
        } else if (prefers_max(a, s.h, p)) {
            st = a.DeleteProfileSetting(s.h, p, PREFERRED_PSTATE_ID);  // back to the profile's default
            if (st != NVAPI_OK) {
                if (why) *why = "DeleteProfileSetting: " + a.err(st);
                return false;
            }
        } else {
            return true;
        }
    }
    st = a.SaveSettings(s.h);
    if (st != NVAPI_OK) {
        if (why) *why = "SaveSettings: " + a.err(st);  // NVAPI_INVALID_USER_PRIVILEGE without admin rights
        return false;
    }
    TD_LOGI("NVIDIA profile for %ls: %s", kExe, on ? "prefer maximum performance" : "removed");
    return true;
}

}  // namespace td::win
