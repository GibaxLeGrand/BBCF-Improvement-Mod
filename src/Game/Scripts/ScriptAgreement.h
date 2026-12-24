#pragma once

#include <array>
#include <cstdint>
#include <cstring>

// Whether both players of an online match load the same script version. Nothing of the game or
// of Steam in here, so tests/scripts can play both sides.
//
// Each side sends its offer (the digest of its version) and an echo of the offer it last got from
// the other. A side agrees once the other's offer equals its own AND the other has echoed it back,
// so neither side can agree while the other has not heard of it. An offer is fixed for as long as
// the pairing lasts: it cannot be withdrawn after the other side agreed.
//
// The two sides do not reach "agreed" at the same instant (one message apart). kSettleMs keeps
// that gap from falling on a match load, and `loaded`, exchanged once the match is up, catches the
// case where it did anyway.
class ScriptAgreement
{
public:
	typedef std::array<uint8_t, 32> Digest;

#pragma pack(push, 1)
	struct Wire
	{
		uint8_t protocol;       // kProtocol
		uint8_t hasLoaded;      // 1 when `loaded` is meaningful
		uint8_t reserved[2];
		uint8_t offer[32];      // all zero = the game's own scripts
		uint8_t echo[32];
		uint8_t loaded[32];     // what this side's match actually loaded, all zero = the game's own
	};
#pragma pack(pop)
	static const uint8_t kProtocol = 1;
	static const uint64_t kSettleMs = 1500;
	static const uint64_t kResendMs = 1000;
	static const uint64_t kSilentMs = 3500;

	// A new pairing: another opponent, or another match with the same one.
	void Begin(uint64_t peer, const Digest& offer)
	{
		*this = ScriptAgreement();
		m_peer = peer;
		m_offer = offer;
	}
	void End() { *this = ScriptAgreement(); }
	bool Active() const { return m_peer != 0; }
	uint64_t Peer() const { return m_peer; }
	const Digest& Offer() const { return m_offer; }

	bool Receive(uint64_t from, const Wire& wire, uint64_t now)
	{
		if (!Active() || from != m_peer || wire.protocol != kProtocol || wire.hasLoaded > 1)
			return false;
		Digest offer, echo;
		memcpy(offer.data(), wire.offer, offer.size());
		memcpy(echo.data(), wire.echo, echo.size());
		if (!m_heard || offer != m_peerOffer)
			m_sendNow = true;   // they are waiting for our echo
		m_heard = true;
		m_lastHeard = now;
		m_peerOffer = offer;
		m_peerEcho = echo;
		memcpy(m_peerLoaded.data(), wire.loaded, m_peerLoaded.size());
		m_peerHasLoaded = wire.hasLoaded != 0;
		const bool match = !IsZero(m_offer) && m_peerOffer == m_offer && m_peerEcho == m_offer;
		if (!match)
			m_matchedAt = 0;
		else if (m_matchedAt == 0)
			m_matchedAt = now ? now : 1;
		return true;
	}

	// Before a match both sides keep repeating themselves, so a silent peer has withdrawn.
	bool Agreed(uint64_t now) const
	{
		return m_matchedAt != 0 && now >= m_matchedAt + kSettleMs && now < m_lastHeard + kSilentMs;
	}
	bool Heard() const { return m_heard; }
	bool SameOffer() const { return m_heard && m_peerOffer == m_offer; }

	void SetLoaded(const Digest& digest)
	{
		m_loaded = digest;
		m_hasLoaded = true;
		m_sendNow = true;
	}
	// Both matches are up and they did not load the same scripts.
	bool LoadMismatch() const { return m_hasLoaded && m_peerHasLoaded && m_loaded != m_peerLoaded; }

	// `periodic`: also repeat what was already said (before a match, never during one).
	bool ShouldSend(uint64_t now, bool periodic) const
	{
		return Active() && (m_sendNow || (periodic && now >= m_lastSent + kResendMs));
	}
	Wire Compose(uint64_t now)
	{
		m_sendNow = false;
		m_lastSent = now;
		Wire wire = {};
		wire.protocol = kProtocol;
		wire.hasLoaded = m_hasLoaded ? 1 : 0;
		memcpy(wire.offer, m_offer.data(), m_offer.size());
		memcpy(wire.echo, m_peerOffer.data(), m_peerOffer.size());
		memcpy(wire.loaded, m_loaded.data(), m_loaded.size());
		return wire;
	}

	static bool IsZero(const Digest& digest)
	{
		for (uint8_t b : digest)
			if (b)
				return false;
		return true;
	}

private:
	uint64_t m_peer = 0;
	Digest m_offer = {}, m_peerOffer = {}, m_peerEcho = {}, m_loaded = {}, m_peerLoaded = {};
	bool m_heard = false, m_hasLoaded = false, m_peerHasLoaded = false, m_sendNow = true;
	uint64_t m_matchedAt = 0, m_lastSent = 0, m_lastHeard = 0;
};
static_assert(sizeof(ScriptAgreement::Wire) == 100, "wire format");
