#ifndef FF_NETPLAY_INPUTS_H
#define FF_NETPLAY_INPUTS_H

/* one sample of lookahead allows a repeated input to travel with its successor */
#define COOP_NEUTRAL 0x8080ffffu
#define COOP_LAST_TICK 0x7ffffffdu

typedef struct COOP_INPUTS
{
    uint32 base, sent, received, verified;
    struct
    {
        uint32 local, remote, check, proof;
        int repeated;
    } frame[4];
} COOP_INPUTS;

static void coop_reset(COOP_INPUTS *p, uint32 tick)
{
    memset(p, 0, sizeof(*p));
    p->base = p->sent = p->received = p->verified = tick;
    p->frame[tick & 3].local = p->frame[tick & 3].remote = COOP_NEUTRAL;
}

/* ordered commands span exactly one or two steps, with a one-byte sequence tag */
#define COOP_PAIR 1u

static uint32 coop_tag(uint32 tick)
{
    return (tick % 63u + 1u) << 1;
}

static int coop_receive(COOP_INPUTS *p, uint32 current, uint32 wire, uint32 input, uint32 proof)
{
    int pair = wire & COOP_PAIR;
    uint32 tick = p->received + 1 + pair;
    if (tick > COOP_LAST_TICK || tick > current + 2 || (wire & ~COOP_PAIR) != coop_tag(tick) || (pair && p->received == p->base))
        return 0;
    if (pair)
    {
        p->frame[(tick - 1) & 3].remote = p->frame[(tick - 2) & 3].remote;
        p->frame[(tick - 1) & 3].repeated = 1;
    }
    p->frame[tick & 3].remote = input;
    /* bind the short tag to its full step even across wraps */
    p->frame[tick & 3].proof = proof ^ tick;
    p->frame[tick & 3].repeated = 0;
    p->received = tick;
    return 1;
}

static uint32 coop_proof(const COOP_INPUTS *p, uint32 tick, int pair)
{
    uint32 check = p->frame[tick & 3].check;
    return pair ? (p->frame[(tick - 1) & 3].check * 16777619u) ^ check : check;
}

static uint32 coop_sample(COOP_INPUTS *p, uint32 tick, uint32 input, uint32 check)
{
    uint32 previous = p->frame[(tick - 1) & 3].local;
    int edge = (uint16)input != (uint16)previous;
    /* sample axes at 15 Hz on the 30 Hz clock and include fresh axes on button edges */
    if (!edge && (tick & 1) && tick != p->base + 1)
        input = previous;
    p->frame[tick & 3].local = input;
    p->frame[tick & 3].check = check;
    int pair = p->sent == tick - 2;
    if (!pair && p->sent != p->base && previous == input)
        return 0;
    return coop_tag(tick) | (pair ? COOP_PAIR : 0);
}

static uint32 coop_wire_proof(const COOP_INPUTS *p, uint32 tick, uint32 wire)
{
    return coop_proof(p, tick, wire & COOP_PAIR) ^ tick;
}

/* verify the entire span before consuming its first command */
static int coop_verify(COOP_INPUTS *p, uint32 current)
{
    while (p->verified < current && p->verified < p->received)
    {
        uint32 tick = p->verified + 1;
        int pair = p->frame[tick & 3].repeated;
        tick += pair;
        if (tick > current)
            break;
        if (coop_proof(p, tick, pair) != p->frame[tick & 3].proof)
            return 0;
        p->verified = tick;
    }
    return 1;
}
#endif
