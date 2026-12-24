#include "ScriptOnline.h"

#include "ScriptPreload.h"

#include "Core/interfaces.h"
#include "Core/Localization.h"
#include "Core/logger.h"
#include "Game/gamestates.h"
#include "Network/Packet.h"
#include "Network/RoomManager.h"
#include "Overlay/NotificationBar/NotificationBar.h"

#include <Windows.h>

namespace ScriptOnline
{
	namespace
	{
		constexpr uint64_t kCompareAfterMs = 4000;

		ScriptAgreement g_agreement;
		std::shared_ptr<const ScriptLibrary::Prepared> g_offered;
		Status g_status = Status_Off;
		bool g_wasLoading = false, g_loadReported = false, g_mismatchShown = false;
		uint64_t g_loadedAt = 0;

		// The opponent, when this match may use a version at all.
		uint64_t FindOpponent(RoomManager* room, Status& status)
		{
			status = Status_NoOpponent;
			if (!g_gameVals.pGameMode || *g_gameVals.pGameMode != GameMode_Online ||
				!room || !room->IsRoomFunctional() || room->IsThisPlayerSpectator())
				return 0;
			RoomType type;
			if (!room->TryGetRoomType(&type) || (type != RoomType_MatchSpectate && type != RoomType_Lobby))
			{
				status = Status_NotAllowed;
				return 0;
			}
			const RoomMemberEntry* self = room->GetThisPlayerRoomMemberEntry();
			if (!self)
				return 0;
			uint64_t opponent = 0;
			// Despite its name this returns everyone else in the room.
			for (const RoomMemberEntry* entry : room->GetOtherRoomMemberEntriesInCurrentMatch())
			{
				if (entry->steamId == 0)
					continue;
				if (!RoomManager::IsSeatedEntry(entry))
				{
					// In a match room everyone unseated watches; in a lobby only those on this match.
					if (type == RoomType_MatchSpectate || entry->matchId == self->matchId)
					{
						status = Status_Spectators;
						return 0;
					}
					continue;
				}
				if (entry->matchId != self->matchId)
					continue;
				if (opponent)
					return 0;
				opponent = entry->steamId;
			}
			if (!opponent)
				return 0;
			IMPlayer player;
			if (!room->FindIMPlayer(opponent, &player) || !player.versionKnown ||
				!(player.features & ModFeature_ScriptVersions))
			{
				status = Status_NoSupport;
				return 0;
			}
			return opponent;
		}

		void Send(RoomManager* room, uint64_t now, bool periodic)
		{
			if (!g_agreement.ShouldSend(now, periodic) || !room || !room->IsRoomFunctional())
				return;
			const ScriptAgreement::Wire wire = g_agreement.Compose(now);
			Packet packet = Packet::Tagged(TaggedTag_ScriptVersion, &wire, sizeof(wire), 0);
			room->SendPacketToSameMatchIMPlayersWithFeature(&packet, ModFeature_ScriptVersions);
		}

		void Stop(Status status)
		{
			g_agreement.End();
			g_offered = nullptr;
			g_status = status;
		}

		void DuringMatch(RoomManager* room, uint64_t now)
		{
			if (!g_agreement.Active())
				return;
			if (!g_loadReported && *g_gameVals.pGameState == GameState_InMatch)
			{
				g_loadReported = true;
				g_loadedAt = now;
				g_agreement.SetLoaded(ScriptPreload::LoadedOnlineDigest());
			}
			Send(room, now, false);
			if (g_loadReported && !g_mismatchShown && now - g_loadedAt > kCompareAfterMs && g_agreement.LoadMismatch())
			{
				g_mismatchShown = true;
				LOG(0, "[Scripts] the two sides loaded different scripts; this match will desync\n");
				if (g_notificationBar)
					g_notificationBar->AddLocalizedNotification([]() {
						return L("You and your opponent did not load the same character scripts. This match will desync: leave it and start again.");
					});
			}
		}
	}

	void Update()
	{
		RoomManager* room = g_interfaces.pRoomManager;
		const uint64_t now = GetTickCount64();
		const int state = g_gameVals.pGameState ? *g_gameVals.pGameState : -1;
		const bool loading = state == GameState_VersusScreen || state == GameState_InMatch;
		if (loading)
		{
			g_wasLoading = true;
			DuringMatch(room, now);
			return;
		}
		if (g_wasLoading)
		{
			// The match is over; the next one is agreed on afresh.
			g_wasLoading = g_loadReported = g_mismatchShown = false;
			Stop(Status_Off);
		}

		const ScriptLibrary::Selection& selection = ScriptLibrary::GetSelection();
		if (!selection.onlineEnabled || selection.online.empty())
		{
			if (!g_agreement.Active())
				g_status = Status_Off;
			// An offer already made stands until this pairing ends.
			if (!g_agreement.Active())
				return;
		}
		Status blocked;
		const uint64_t opponent = FindOpponent(room, blocked);
		if (!opponent)
		{
			Stop(blocked);
			return;
		}
		if (!g_agreement.Active() || g_agreement.Peer() != opponent)
		{
			const auto prepared = ScriptLibrary::Get(selection.online);
			if (!prepared || ScriptAgreement::IsZero(prepared->digest))
			{
				Stop(Status_NotReady);
				return;
			}
			g_offered = prepared;
			g_agreement.Begin(opponent, prepared->digest);
		}
		Send(room, now, true);
		g_status = g_agreement.Agreed(now) ? Status_Agreed
			: g_agreement.Heard() && !g_agreement.SameOffer() ? Status_Different : Status_Waiting;
	}

	void Receive(uint64_t from, const unsigned char* payload)
	{
		ScriptAgreement::Wire wire;
		memcpy(&wire, payload, sizeof(wire));
		g_agreement.Receive(from, wire, GetTickCount64());
	}

	Status GetStatus() { return g_status; }

	std::shared_ptr<const ScriptLibrary::Prepared> AgreedVersion()
	{
		return g_agreement.Agreed(GetTickCount64()) ? g_offered : nullptr;
	}
}
