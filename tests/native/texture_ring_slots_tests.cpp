#include "BrowserTextureRingSlots.h"

#include <cstdio>
#include "check.h"

using osfui::browser::kRingSlots;
using osfui::browser::TextureRingSlots;

namespace
{
	// Publishes into the acquired slot and returns its serial.
	std::uint64_t PublishNext(TextureRingSlots& a_slots, std::uint32_t& a_slot)
	{
		const auto slot = a_slots.Acquire();
		CHECK(slot.has_value());
		a_slot = slot.value_or(0);
		const auto serial = a_slots.NextSerial();
		a_slots.Published(a_slot, serial);
		return serial;
	}
}

int main()
{
	static_assert(kRingSlots >= 2);
	TextureRingSlots slots;
	CHECK(slots.Serial() == 0);
	CHECK(!slots.Latest());
	CHECK(slots.Acquire() == 0u);

	// Round-robin through an empty ring; each publish reserves its slot.
	std::uint32_t slot = 0;
	for (std::uint32_t i = 0; i < kRingSlots; ++i) {
		CHECK(PublishNext(slots, slot) == i + 1);
		CHECK(slot == i);
		CHECK(slots.Latest() == i);
	}
	CHECK(!slots.Acquire()); // every slot is held by the game: backpressure

	// An ack for an older serial than the slot holds does not free it.
	CHECK(slots.Acknowledge(1, 1));
	CHECK(!slots.Acquire());
	// A serial that was never issued is ignored rather than freeing the slot early.
	CHECK(slots.Acknowledge(1, slots.Serial() + 1));
	CHECK(!slots.Acquire());
	// Out-of-range slots are reported to the caller.
	CHECK(!slots.Acknowledge(kRingSlots, 1));

	// The matching ack frees exactly that slot, even though the round-robin cursor is at 0.
	CHECK(slots.Acknowledge(1, 2));
	CHECK(slots.Acquire() == 1u);
	CHECK(PublishNext(slots, slot) == kRingSlots + 1);
	CHECK(slot == 1);
	CHECK(slots.Latest() == 1u);
	CHECK(!slots.Acquire());

	// Acks are monotonic: a stale duplicate cannot re-reserve a freed slot.
	CHECK(slots.Acknowledge(0, 1));
	CHECK(slots.Acknowledge(0, 0));
	CHECK(slots.Acquire() == 0u);

	// Several free slots: the search starts after the last publish (slot 1), so slot 2 wins.
	CHECK(slots.Acknowledge(2, 3));
	CHECK(slots.Acquire() == 2u);

	// A new ring starts empty at slot 0; serials keep counting so old acks stay harmless.
	const auto before = slots.Serial();
	slots.Reset();
	CHECK(!slots.Latest());
	CHECK(slots.Acquire() == 0u);
	CHECK(PublishNext(slots, slot) == before + 1);
	CHECK(slot == 0);
	CHECK(slots.Acknowledge(0, before)); // a late ack from the replaced ring
	CHECK(slots.Acquire() == 1u);
	for (std::uint32_t i = 1; i < kRingSlots; ++i) PublishNext(slots, slot);
	CHECK(!slots.Acquire()); // slot 0 is still held: the late ack did not release it
	CHECK(slots.Acknowledge(0, before + 1));
	CHECK(slots.Acquire() == 0u);

	std::printf("texture_ring_slots_tests: %d checks, %d failures\n", g_checks, g_failures);
	return g_failures ? 1 : 0;
}
