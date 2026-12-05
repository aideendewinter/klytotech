/* scripts/AgentWatch.c: on the player. Says when an agent (a character
 * living offscreen, docs/manual/gameplay/agents.md) has walked into the
 * zones around the player and become an entity, and when it leaves. */
// [script]
#include "kly/script.h"

#define AGENT_WATCH_FIELDS(F) F(uint32_t, near, KLY_READ_ONLY)
KLY_SCRIPT(AgentWatch, AGENT_WATCH_FIELDS, on_update)
KLY_SCRIPT_OPTIONS(AgentWatch, .player = true)

static void AgentWatch_on_update(KlyScript *s, AgentWatch *self, float dt) {
    (void)dt;
    /* Agents that are entities right now carry the KlyAgent component. */
    KlyEntity agents[16];
    uint32_t n = kly_find_all_with(s, KlyAgent, agents, 16);
    if (n == self->near) return;
    for (uint32_t i = 0; i < n && i < 16 && n > self->near; i++)
        kly_print(s, "agent %s is nearby, %.0f m away", kly_name(s, agents[i]) ? kly_name(s, agents[i]) : "(unnamed)",
                  kly_distance(s, kly_self(s), agents[i]));
    if (n < self->near) kly_print(s, "an agent went offscreen");
    self->near = n;
}
// [/script]
