#pragma once

struct NetGameServer_t
{
	// the name and description of this listing, which will be display to the
	// client's server browser
	string name;
	string description;

	// whether or not this is a visible 'public' gameserver; this is only used
	// on the masterserver to determine whether or not to broadcast your
	// listing from there
	bool hidden = true;

	// the level and playlist of the server, which will be display to the
	// client's server browser
	string map;
	string playlist;

	// S2M ONLY: the address and port of the server, validated and set from the
	// masterserver
	// [ C2M DEPRECATED ]: Clients must now connect using the serverId value below. These members are preserved for sending from the SV only.
	string address;
	int port = NULL;

	// S2M ONLY: the base64 net key used to decrypt game packets, the client has to
	// install this before issuing a connectionless packet
	string netKey;

	// unique identifier for the server
	// the client uses this to request authentication for connection to the server
	string serverId;

	// version identifiers used to check if the gameserver and gameclient are
	// compatible with each other
	unsigned int checksum = NULL;
	string versionId;

	// current amount of players, and the maximum allowed for this gameserver
	int numPlayers = NULL;
	int maxPlayers = NULL;

	// the issue time of this listing
	int64_t timeStamp = -1;

	// transport mode ("steam" for Steam SDR/P2P relay without port forwarding, or "udp" for direct UDP)
	string transport;

	// host SteamID64 when advertising over Steam transport (user ID on listen server, GameServer ID on dedicated)
	string steamId;

	// Steam SDR telemetry: estimated RTT in ms (-1 if unknown), opaque SDR ping location,
	// auto-detected Valve POP region tag (e.g. "NA-EAST", "EU-WEST"), and server tickrate in Hz.
	int ping = -1;
	string pingLocation;
	string region;
	int tickRate = 0;
};
