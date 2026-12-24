#pragma once

#include "ScriptAgreement.h"
#include "ScriptLibrary.h"

#include <memory>

// A script version in an online match: only when both players offer the same one, in a player room
// or a lobby, with nobody watching. Anything else is the game's own scripts. Scripts are never
// sent; the players share the version's folder themselves and only its digest is compared.
namespace ScriptOnline
{
	enum Status
	{
		Status_Off,           // nothing offered
		Status_NotReady,      // the offered version has errors or is still being prepared
		Status_NoOpponent,    // not seated against anyone
		Status_NotAllowed,    // ranked, or a room type this stays out of
		Status_Spectators,    // someone is watching
		Status_NoSupport,     // the opponent's mod does not have this
		Status_Waiting,
		Status_Different,     // the opponent offers another version, or none
		Status_Agreed,
	};

	void Update();
	void Receive(uint64_t from, const unsigned char* payload);
	Status GetStatus();
	// The version both sides agreed on, or null.
	std::shared_ptr<const ScriptLibrary::Prepared> AgreedVersion();
}
