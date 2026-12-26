#pragma once
#ifndef DEDICATED
#include "common/sdkdefs.h"
#include "windows/resource.h"
#include "networksystem/serverlisting.h"
#include "networksystem/pylon.h"
#include "networksystem/statsclient.h"
#include "steamsdk/steamplatform.h"
#include "thirdparty/imgui/misc/imgui_utility.h"

#include "imgui_surface.h"

class CBrowser : public CImguiSurface
{
public:
    CBrowser(void);
    virtual ~CBrowser(void);

    virtual bool Init(void);
    virtual void Shutdown(void);

    virtual void RunFrame(void);
    virtual void RunIdleTick(void) override { RunTask(); }
    void RunTask(void);

    virtual bool DrawSurface(void);

    void DrawBrowserPanel(void);
    void DrawFriendsPanel(void);
    void DrawPartyPanel(void);
    void DrawStatsPanel(void);
    void RefreshServerList(void);
    void RefreshFriendsList(void);

    void HiddenServersModal(void);

    void HandleInvalidFields(const bool offline);
    void SyncPlaylistDefaults(const char* pszPlaylist);
    void ApplyHostMatchSettings(void);
    void DrawHostPanel(void);
    void DrawLiveMatchSettingsPanel(void);

    void UpdateHostingStatus(void);
    void InstallHostingDetails(const bool postFailed, const string& hostMessage, const string& hostToken, const CNetAdr& hostIp);
    void SendHostingPostRequest(NetGameServer_t& gameServer);

    void ProcessCommand(const char* pszCommand) const;

public:
    // Command callbacks
    static void ToggleBrowser_f();

private:
    inline void SetServerListMessage(const char* const message) { m_serverListMessage = message; };
    inline void SetHostMessage(const char* const message) { m_hostMessage = message; }
    inline void SetHostToken(const char* const message) { m_hostToken = message; }

private:
    bool m_reclaimFocusOnTokenField;
    bool m_queryNewListNonRecursive; // When set, refreshes the server list once the next frame.
    bool m_queryGlobalBanList;
    char m_serverTokenTextBuf[128];
    char m_serverAddressTextBuf[128];
    char m_serverNetKeyTextBuf[45];

    ID3D11ShaderResourceView* m_lockedIconShaderResource;
    MODULERESOURCE m_lockedIconDataResource;

    ////////////////////
    //   Server List  //
    ////////////////////
    ImGuiTextFilter m_serverBrowserTextFilter;
    string m_serverListMessage;
    string m_selectedServerId;
    int    m_activeTab;  // 0=Browse, 1=Friends, 2=Party, 3=Stats, 4=Host Match, 5=Match Settings (when live)
    int    m_modeFilter; // 0=All, 1=BR, 2=TDM, 3=Arenas, 4=Range, 5=Friends, 6=Favorites, 7=History
    int    m_quickMatchPlaylistIdx;

    ////////////////////
    //  Party & Stats //
    ////////////////////
    char   m_partyChatInputBuf[256];
    bool   m_partyLocalReady;
    int    m_statsLeaderboardMetric; // 0=Kills, 1=Wins, 2=Damage, 3=XP
    bool   m_statsLeaderboardFetched;

    ////////////////////
    //  Steam Friends //
    ////////////////////
    std::vector<SteamPlatform::FriendInfo_t> m_cachedFriends;
    ImGuiTextFilter m_friendsTextFilter;
    int    m_friendsFilter; // 0=All, 1=In Match, 2=In Lobby

    ////////////////////
    //   Host Server  //
    ////////////////////
    string m_hostMessage;
    string m_hostToken;
    ImVec4 m_hostMessageColor;

    ////////////////////
    // Private Server //
    ////////////////////
    string m_hiddenServerRequestMessage;
    ImVec4 m_hiddenServerMessageColor;

    string m_serverName;
    string m_serverDescription;

    string m_levelName;
    string m_modeName;

    int  m_maxPlayers;
    int  m_squadSize;     // 0 = Auto, 1 = Solo, 2 = Duo, 3 = Trio, 4 = Quad
    int  m_tickRateIndex; // 0 = 20 Hz, 1 = 30 Hz, 2 = 60 Hz, 3 = 120 Hz
    int  m_botFillMode;   // 0 = Off, 1 = 12, 2 = 30, 3 = Full
    int  m_botDiffIndex;  // 0 = Easy, 1 = Med, 2 = Hard, 3 = Max
    int  m_botCount;
    bool m_showServerTools;

    // Live Match Settings tab state
    char m_playlistVarFilter[64];
    bool m_frCombatDummies;
    bool m_frThirdPerson;
    bool m_frFriendlyFire;
};

extern CBrowser g_Browser;
#endif
