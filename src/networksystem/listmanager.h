#ifndef LISTMANAGER_H
#define LISTMANAGER_H
#include <networksystem/serverlisting.h>

namespace SteamPlatform
{
	struct ServerListing_t;
}

bool ServerList_SetSteamSessionTicketCVars(uint64_t targetSteamId);

class CServerListManager
{
public:
	CServerListManager();

	bool RefreshServerList(string& outMessage, size_t& numServers);
	void ClearServerList(void);

	void ConnectToServer(const string& svIp, const int nPort, const string& svNetKey) const;
	void ConnectToServer(const string& svServer, const string& svNetKey) const;

	void ConnectToServerById(const string svId) const;
	void ConnectToSteamServer(const SteamPlatform::ServerListing_t& server) const;

	// TODO: make private!
	vector<NetGameServer_t> m_vServerList;
	mutable CThreadFastMutex m_Mutex;
};

extern CServerListManager g_ServerListManager;
#endif // LISTMANAGER_H
