#pragma once

// The weapon script supplies the actual gains, so a new consumable needs no parallel SDK enum
class ChainHealQueue
{
public:
    enum Mode { Off, Single, Auto };
    static constexpr int None = -1;

    struct Item
    {
        int type = None;
        int health = 0;
        int shields = 0;
        int count = 0;
        int missingHealth = 0;
        int missingShields = 0;
    };

    void Begin(const Item& item, Mode mode, float now, float delay)
    {
        const bool repeat = mode == Auto && m_repeatNext == item.type;
        *this = {};
        m_current = item;
        m_mode = mode;
        m_readyAt = now + delay;

        // Auto only repeats an item the player explicitly queued
        if (repeat && CanFollow(item))
            m_queued = item.type;
    }

    void Queue(const Item& item, float now)
    {
        if (m_mode == Off || now <= m_readyAt || item.type == m_queued || !CanFollow(item))
            return;

        // Changing a queued item overrides Auto for this transition
        m_replaced = m_queued != None;
        m_queued = item.type;
    }

    int Queued() const { return m_queued; }

    bool Clear()
    {
        const bool hadItem = m_queued != None;
        m_queued = None;
        m_replaced = false;
        m_repeatNext = None;
        return hadItem;
    }

    int Finish(bool completed)
    {
        const int next = completed ? m_queued : None;
        const bool repeat = m_mode == Auto && !m_replaced;
        *this = {};
        if (repeat)
            m_repeatNext = next;
        return next;
    }

private:
    bool CanFollow(const Item& item) const
    {
        // the inventory still includes the in-progress item
        // non healing consumables (an accelerant) cannot start or extend a chain, nobody uses them anyway
        if (m_current.type == None || (m_current.health <= 0 && m_current.shields <= 0))
            return false;
        if (item.type == None || item.count <= (item.type == m_current.type ? 1 : 0))
            return false;

        return (item.health > 0 && item.missingHealth > m_current.health)
            || (item.shields > 0 && item.missingShields > m_current.shields);
    }

    Mode m_mode = Off;
    Item m_current;
    float m_readyAt = 0;
    int m_queued = None;
    int m_repeatNext = None;
    bool m_replaced = false;
};

class CSquirrelVM;
void ChainHeal_RegisterClientFunctions(CSquirrelVM* s);
