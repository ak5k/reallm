#include <load_reaper_api.h>

#include "reallm.h"
#include "reaper_version.h"

extern "C"
{
REAPER_PLUGIN_DLL_EXPORT auto REAPER_PLUGIN_ENTRYPOINT(REAPER_PLUGIN_HINSTANCE hInstance, reaper_plugin_info_t* rec)
    -> int
{
    (void)hInstance;
    if (rec == nullptr) // quit
    {
        reallm::Unregister();
        return 0;
    }

    // Stays loaded but idle when it can't start: REAPER 7.86 crashes on quit after an entry
    // point returned 0.
    if (!LoadReaperApi("ReaLlm", rec->GetFunc, {"ShowConsoleMsg", "GetAudioDeviceInfo", "GetSetMediaTrackInfo_String"}))
    {
        return 1;
    }
    if (rec->GetFunc("Llm_Do"))
    {
        ReportLoadFailure("ReaLlm", "another copy of it is already loaded");
    }
    else if (reallm::ParseReaperVersion(GetAppVersion()) < 575)
    {
        char reason[128] = "";
        snprintf(reason, sizeof(reason), "it needs REAPER 5.75 or later, but this is %s", GetAppVersion());
        ReportLoadFailure("ReaLlm", reason);
    }
    else
    {
        reallm::Register();
    }
    return 1;
}
}
