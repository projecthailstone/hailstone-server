/*	EQEmu: EQEmulator

	Copyright (C) 2001-2026 EQEmu Development Team

	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; either version 3 of the License, or
	(at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with this program. If not, see <http://www.gnu.org/licenses/>.
*/
#pragma once

#include "common/linked_list.h"
#include "common/timer.h"

#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

class Client;

// Joins and reservations must compare the same spelling, including after a UCS restart.
inline std::string CapitaliseName(std::string name)
{
	for (size_t i = 0; i < name.size(); ++i) {
		const auto c = static_cast<unsigned char>(name[i]);
		name[i] = static_cast<char>(i == 0 ? std::toupper(c) : std::tolower(c));
	}
	return name;
}

#define SYSTEM_OWNER std::string("*System*")

class ChatChannel {

public:

	ChatChannel(const std::string& inName, const std::string& inOwner, const std::string& inPassword, bool inPermanent, int inMinimumStatus = 0);
	~ChatChannel();

	void AddClient(Client *c);
	bool RemoveClient(Client *c);
	bool IsClientInChannel(Client *c);

	int MemberCount(int Status);
	const std::string &GetName() { return m_name; }
	void SendMessageToChannel(const std::string& Message, Client* Sender);
	bool CheckPassword(const std::string& in_password) { return m_password.empty() || m_password == in_password; }
	void SetPassword(const std::string& in_password);
	bool IsOwner(const std::string& name) { return (m_owner == name); }
	const std::string& GetPassword() { return m_password; }
	void SetOwner(const std::string& in_owner);
	std::string& GetOwnerName();
	void SetTemporary();
	void SetPermanent();
	void SendChannelMembers(Client *c);
	int GetMinStatus() { return m_minimum_status; }
	bool ReadyToDelete() { return m_delete_timer.Check(); }
	void SendOPList(Client *c);
	void AddInvitee(const std::string &Invitee);
	void RemoveInvitee(std::string Invitee);
	bool IsInvitee(std::string Invitee);
	void AddModerator(const std::string &Moderator);
	void RemoveModerator(const std::string &Moderator);
	bool IsModerator(std::string Moderator);
	void AddVoice(const std::string &Voiced);
	void RemoveVoice(const std::string &Voiced);
	bool HasVoice(std::string Voiced);
	inline bool IsModerated() { return m_moderated; }
	void SetModerated(bool inModerated);

	friend class ChatChannelList;

private:

	std::string m_name;
	std::string m_owner;
	std::string m_password;

	bool m_permanent;
	bool m_moderated;

	int m_minimum_status;

	Timer m_delete_timer;

	LinkedList<Client*> m_clients_in_channel;

	std::vector<std::string> m_moderators;
	std::vector<std::string> m_invitees;
	std::vector<std::string> m_voiced;

};

class ChatChannelList {

public:
	ChatChannel* CreateChannel(const std::string& name, const std::string& owner, const std::string& password, bool permanent, int minimum_status, bool save_to_database = false);
	ChatChannel* FindChannel(const std::string& name);
	ChatChannel* AddClientToChannel(std::string channel_name, Client* c, bool command_directed = false);
	ChatChannel* RemoveClientFromChannel(const std::string& in_channel_name, Client* c, bool command_directed = false);
	void RemoveChannel(ChatChannel *Channel);
	void RemoveAllChannels();
	void SendAllChannels(Client *c);
	void Process();
	static inline std::vector<std::string> GetBlockedChannelNames() { return m_blocked_channel_names; }
	static inline std::vector<std::string> GetFilteredNames() { return m_filtered_names; }
	static inline void ClearChannelBlockList() { m_blocked_channel_names.clear(); };
	static inline void ClearFilteredNameList() { m_filtered_names.clear(); };
	static void AddToChannelBlockList(const std::string& name)
	{
		if (!name.empty() && !IsOnChannelBlockList(name)) m_blocked_channel_names.push_back(CapitaliseName(name));
	}
	static void AddToFilteredNames(const std::string& name);
	static bool IsOnChannelBlockList(const std::string& name)
	{
		const auto& names = m_blocked_channel_names;
		return std::find(names.begin(), names.end(), CapitaliseName(name)) != names.end();
	}
	static bool IsOnFilteredNameList(const std::string& channel_name);
	static inline void SetFilteredNameList(const std::vector<std::string>& new_list) { m_filtered_names = new_list; }
private:

	LinkedList<ChatChannel*> ChatChannels;
	static inline std::vector<std::string> m_blocked_channel_names;
	static inline std::vector<std::string> m_filtered_names;

};
