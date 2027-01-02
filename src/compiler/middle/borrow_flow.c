/* Fixpoints over the graph. Backwards: which variables can still be used. Forwards: which
 * may own what they have. Then, for each loan, which variables hold it where, leaving out
 * those that cannot be used any more. All of them only grow sets that are bounded, so they
 * end for every graph. */
#include "compiler/middle/borrow_flow.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef enum { OP_USE, OP_KILL, OP_COPY, OP_LOAN, OP_ACCESS, OP_ESCAPE, OP_THROUGH } OpType;

typedef struct {
    uint8_t type;
    uint8_t kind;      /* LoanKind or AccessKind */
    bool    reborrow;
    bool    last_from; /* nothing uses `from` after this */
    bool    last_to;
    bool    of_owner;  /* a loan of the variable itself, not of what it borrows */
    int     to;
    int     from;      /* also the variable of the place */
    int     path;
    int     length;
    int     at;
    int     loan;      /* number of the loan this makes, or -1 */
    bool    lends;     /* whether it does: not every copy that could */
    uint8_t access;    /* of the conflict, an AccessKind */
    int     conflict;  /* number of the loan that forbids this, or -1 */
    int     conflict_holder;
} Op;

typedef struct {
    int* items;
    int  count;
    int  capacity;
} IntList;

typedef struct {
    int block;
    int index;
} LoanSite;

typedef struct {
    Op*     ops;
    int     count;
    int     capacity;
    IntList next;
    IntList before;
    bool    reached;
} Block;

struct BorrowFlow {
    Block*  blocks;
    int     block_count;
    int     block_capacity;
    int     var_count;
    IntList paths;
    /* While solving. */
    LoanSite* loans;
    int     loan_count;
    bool    copies_may_lend;
    int*    holder;     /* by variable: its number among those that can hold a loan, or -1 */
    int     holder_count;
};

static void* grow(void* items, int* capacity, int count, size_t size) {
    if (count < *capacity) return items;
    *capacity = *capacity ? *capacity * 2 : 8;
    items = realloc(items, (size_t)*capacity * size);
    if (!items) abort();
    return items;
}

static void* zeroed(size_t count, size_t size) {
    void* memory = calloc(count ? count : 1, size);
    if (!memory) abort();
    return memory;
}

static void push(IntList* list, int value) {
    list->items = grow(list->items, &list->capacity, list->count, sizeof(int));
    list->items[list->count++] = value;
}

/* ── Description ─────────────────────────────────────────────────────── */

BorrowFlow* borrow_flow_new(void) {
    return zeroed(1, sizeof(BorrowFlow));
}

void borrow_flow_free(BorrowFlow* flow) {
    if (!flow) return;
    for (int i = 0; i < flow->block_count; i++) {
        free(flow->blocks[i].ops);
        free(flow->blocks[i].next.items);
        free(flow->blocks[i].before.items);
    }
    free(flow->blocks);
    free(flow->paths.items);
    free(flow);
}

int borrow_flow_var(BorrowFlow* flow) {
    return flow->var_count++;
}

int borrow_flow_block(BorrowFlow* flow) {
    flow->blocks = grow(flow->blocks, &flow->block_capacity, flow->block_count, sizeof(Block));
    memset(&flow->blocks[flow->block_count], 0, sizeof(Block));
    return flow->block_count++;
}

void borrow_flow_edge(BorrowFlow* flow, int from, int to) {
    push(&flow->blocks[from].next, to);
    push(&flow->blocks[to].before, from);
}

static Op* add_op(BorrowFlow* flow, int block, OpType type, int to, int from, int at) {
    Block* b = &flow->blocks[block];
    Op* op;
    b->ops = grow(b->ops, &b->capacity, b->count, sizeof(Op));
    op = &b->ops[b->count++];
    memset(op, 0, sizeof(*op));
    op->type = (uint8_t)type;
    op->to = to;
    op->from = from;
    op->at = at;
    return op;
}

static void set_path(BorrowFlow* flow, Op* op, BorrowPlace place) {
    op->path = flow->paths.count;
    op->length = place.length;
    for (int i = 0; i < place.length; i++) push(&flow->paths, place.path[i]);
}

void borrow_flow_use(BorrowFlow* flow, int block, int var) {
    add_op(flow, block, OP_USE, -1, var, 0);
}

void borrow_flow_kill(BorrowFlow* flow, int block, int var) {
    add_op(flow, block, OP_KILL, var, -1, 0);
}

void borrow_flow_copy(BorrowFlow* flow, int block, int to, int from, bool reborrow, int at) {
    Op* op;
    if (to == from) return;
    op = add_op(flow, block, OP_COPY, to, from, at);
    op->kind = LOAN_MUT;
    op->reborrow = reborrow;
}

void borrow_flow_loan(BorrowFlow* flow, int block, int to, LoanKind kind, BorrowPlace place,
                      int at) {
    Op* op = add_op(flow, block, OP_LOAN, to, place.var, at);
    op->kind = (uint8_t)kind;
    set_path(flow, op, place);
}

void borrow_flow_access(BorrowFlow* flow, int block, AccessKind kind, BorrowPlace place, int at) {
    Op* op = add_op(flow, block, OP_ACCESS, -1, place.var, at);
    op->kind = (uint8_t)kind;
    set_path(flow, op, place);
}

void borrow_flow_escape(BorrowFlow* flow, int block, int var, int at) {
    add_op(flow, block, OP_ESCAPE, -1, var, at);
}

void borrow_flow_write_through(BorrowFlow* flow, int block, int var, int at) {
    add_op(flow, block, OP_THROUGH, -1, var, at);
}

/* ── Variables that can hold loans ───────────────────────────────────── */

typedef struct {
    IntList* to; /* by variable: where its value is copied */
    bool*    mark;
    IntList  work;
} Spread;

static void mark(Spread* spread, int var) {
    if (spread->mark[var]) return;
    spread->mark[var] = true;
    push(&spread->work, var);
}

static void spread_marks(Spread* spread) {
    while (spread->work.count > 0) {
        const int var = spread->work.items[--spread->work.count];
        for (int i = 0; i < spread->to[var].count; i++) mark(spread, spread->to[var].items[i]);
    }
}

/* Numbers the loans and the variables that matter, whatever the paths. */
static void find_holders(BorrowFlow* flow) {
    Spread spread = { zeroed((size_t)flow->var_count, sizeof(IntList)),
                      zeroed((size_t)flow->var_count, sizeof(bool)), { 0 } };
    int capacity = 0;
    flow->loans = NULL;
    flow->loan_count = 0;
    flow->holder_count = 0;
    flow->copies_may_lend = false;
    flow->holder = zeroed((size_t)flow->var_count, sizeof(int));

    for (int b = 0; b < flow->block_count; b++) {
        flow->blocks[b].reached = false;
        for (int i = 0; i < flow->blocks[b].count; i++) {
            Op* op = &flow->blocks[b].ops[i];
            op->loan = -1;
            op->conflict = -1;
            op->lends = false;
            if (op->type == OP_COPY || op->type == OP_LOAN) push(&spread.to[op->from], op->to);
        }
    }
    /* First the copies of exclusive borrows, which are loans themselves. */
    for (int b = 0; b < flow->block_count; b++)
        for (int i = 0; i < flow->blocks[b].count; i++) {
            const Op* op = &flow->blocks[b].ops[i];
            if (op->type == OP_LOAN && op->kind == LOAN_MUT) mark(&spread, op->to);
        }
    spread_marks(&spread);
    for (int b = 0; b < flow->block_count; b++)
        for (int i = 0; i < flow->blocks[b].count; i++) {
            Op* op = &flow->blocks[b].ops[i];
            if (op->type != OP_LOAN &&
                !(op->type == OP_COPY && op->reborrow && spread.mark[op->from]))
                continue;
            flow->loans = grow(flow->loans, &capacity, flow->loan_count, sizeof(LoanSite));
            flow->loans[flow->loan_count].block = b;
            flow->loans[flow->loan_count].index = i;
            op->loan = flow->loan_count++;
            op->lends = op->type == OP_LOAN;
            flow->copies_may_lend |= op->type == OP_COPY;
        }
    /* Then everything that can hold a loan of any kind. */
    for (int i = 0; i < flow->loan_count; i++)
        mark(&spread, flow->blocks[flow->loans[i].block].ops[flow->loans[i].index].to);
    spread_marks(&spread);
    for (int v = 0; v < flow->var_count; v++) {
        flow->holder[v] = spread.mark[v] ? flow->holder_count++ : -1;
        free(spread.to[v].items);
    }
    free(spread.to);
    free(spread.mark);
    free(spread.work.items);
}

/* ── Liveness ────────────────────────────────────────────────────────── */

static bool has_bit(const uint64_t* set, int bit) {
    return bit >= 0 && (set[bit / 64] >> (bit % 64) & 1) != 0;
}

static void set_bit(uint64_t* set, int bit) {
    if (bit >= 0) set[bit / 64] |= (uint64_t)1 << (bit % 64);
}

static void clear_bit(uint64_t* set, int bit) {
    if (bit >= 0) set[bit / 64] &= ~((uint64_t)1 << (bit % 64));
}

/* From what is live behind the block to what is live before it. A copy uses its source
 * only if the copy is used, but lending a borrow on exclusively needs it in any case. */
static void scan_back(const BorrowFlow* flow, Block* block, uint64_t* live) {
    for (int i = block->count - 1; i >= 0; i--) {
        Op* op = &block->ops[i];
        const int to = op->to >= 0 ? flow->holder[op->to] : -1;
        const int from = op->from >= 0 ? flow->holder[op->from] : -1;
        op->last_to = !has_bit(live, to);
        op->last_from = !has_bit(live, from);
        switch (op->type) {
            case OP_COPY:
            case OP_LOAN:
                if (!op->last_to) {
                    clear_bit(live, to);
                    set_bit(live, from);
                } else if (op->type == OP_LOAN && op->kind == LOAN_MUT) {
                    set_bit(live, from);
                }
                break;
            case OP_KILL:
                clear_bit(live, to);
                break;
            case OP_ACCESS:
                break;
            default:
                set_bit(live, from);
                break;
        }
    }
}

/* The blocks that still have something to do, in the order in which control gets to them
 * or in the reverse one. A block then comes after most of those that it depends on. */
typedef struct {
    int*  order;    /* blocks */
    int*  rank;     /* by block: where it is in `order` */
    bool* waiting;  /* by rank */
    int   blocks;
    int   low;      /* nobody waits before this */
    int   count;
} Queue;

static void enqueue(Queue* queue, int block) {
    const int rank = queue->rank[block];
    if (queue->waiting[rank]) return;
    queue->waiting[rank] = true;
    queue->count++;
    if (rank < queue->low) queue->low = rank;
}

static int dequeue(Queue* queue) {
    while (!queue->waiting[queue->low]) queue->low++;
    queue->waiting[queue->low] = false;
    queue->count--;
    return queue->order[queue->low];
}

/* Goes through the graph depth first. A block takes its place after all behind it. */
static void init_queue(Queue* queue, const BorrowFlow* flow) {
    const size_t blocks = (size_t)flow->block_count;
    int* edge = zeroed(blocks, sizeof(int)); /* by block: the next one to take */
    int* stack = zeroed(blocks, sizeof(int));
    int place = flow->block_count;
    queue->order = zeroed(blocks, sizeof(int));
    queue->rank = zeroed(blocks, sizeof(int));
    queue->waiting = zeroed(blocks, sizeof(bool));
    queue->blocks = flow->block_count;
    queue->low = 0;
    queue->count = 0;
    for (size_t b = 0; b < blocks; b++) queue->rank[b] = -1;
    /* The first block last, so that what it cannot reach comes behind. */
    for (int start = flow->block_count - 1; start >= 0; start--) {
        int depth = 0;
        if (start > 0 && flow->blocks[start].before.count > 0) continue;
        if (queue->rank[start] >= 0) continue;
        queue->rank[start] = 0;
        stack[depth++] = start;
        while (depth > 0) {
            const int b = stack[depth - 1];
            const IntList* next = &flow->blocks[b].next;
            if (edge[b] < next->count) {
                const int to = next->items[edge[b]++];
                if (queue->rank[to] >= 0) continue;
                queue->rank[to] = 0;
                stack[depth++] = to;
                continue;
            }
            depth--;
            queue->order[--place] = b;
        }
    }
    /* Loops that nothing leads to. */
    for (int b = 0; b < flow->block_count; b++)
        if (queue->rank[b] < 0) queue->order[--place] = b;
    for (int rank = 0; rank < flow->block_count; rank++) queue->rank[queue->order[rank]] = rank;
    free(edge);
    free(stack);
}

static void reverse_queue(Queue* queue) {
    for (int i = 0, j = queue->blocks - 1; i < j; i++, j--) {
        const int block = queue->order[i];
        queue->order[i] = queue->order[j];
        queue->order[j] = block;
    }
    for (int rank = 0; rank < queue->blocks; rank++) queue->rank[queue->order[rank]] = rank;
    queue->low = 0;
}

static void free_queue(Queue* queue) {
    free(queue->order);
    free(queue->rank);
    free(queue->waiting);
}

/* One set for each block: the holders that are live at its start. */
static uint64_t* find_live(BorrowFlow* flow, Queue* queue, size_t words) {
    uint64_t* live = zeroed((size_t)flow->block_count * words, sizeof(uint64_t));
    uint64_t* now = zeroed(words, sizeof(uint64_t));
    for (int b = flow->block_count - 1; b >= 0; b--) enqueue(queue, b);
    while (queue->count > 0) {
        const int b = dequeue(queue);
        Block* block = &flow->blocks[b];
        uint64_t* in = live + (size_t)b * words;
        memset(now, 0, words * sizeof(uint64_t));
        for (int i = 0; i < block->next.count; i++)
            for (size_t w = 0; w < words; w++)
                now[w] |= live[(size_t)block->next.items[i] * words + w];
        scan_back(flow, block, now);
        if (memcmp(in, now, words * sizeof(uint64_t)) == 0) continue;
        memcpy(in, now, words * sizeof(uint64_t));
        for (int i = 0; i < block->before.count; i++) enqueue(queue, block->before.items[i]);
    }
    free(now);
    return live;
}

/* ── Variables that own ──────────────────────────────────────────────── */

/* Decides for each loan whether it may be one of a value that the variable owns, rather
 * than of what the variable borrows. */
static void find_owners(BorrowFlow* flow, Queue* queue, size_t words) {
    uint64_t* owns = zeroed((size_t)flow->block_count * words, sizeof(uint64_t));
    uint64_t* now = zeroed(words, sizeof(uint64_t));
    /* What is used without having been given a value came from outside. */
    memset(owns, 0xff, words * sizeof(uint64_t));
    flow->blocks[0].reached = true;
    enqueue(queue, 0);
    while (queue->count > 0) {
        const int b = dequeue(queue);
        Block* block = &flow->blocks[b];
        memcpy(now, owns + (size_t)b * words, words * sizeof(uint64_t));
        for (int i = 0; i < block->count; i++) {
            Op* op = &block->ops[i];
            const int from = op->from >= 0 ? flow->holder[op->from] : -1;
            const bool from_owns = from < 0 || has_bit(now, from);
            if (op->type == OP_LOAN) op->of_owner = from_owns;
            if (op->to < 0) continue;
            if (op->type == OP_KILL || (op->type == OP_COPY && from_owns))
                set_bit(now, flow->holder[op->to]);
            else
                clear_bit(now, flow->holder[op->to]);
        }
        for (int i = 0; i < block->next.count; i++) {
            Block* next = &flow->blocks[block->next.items[i]];
            uint64_t* in = owns + (size_t)block->next.items[i] * words;
            bool more = !next->reached;
            next->reached = true;
            for (size_t w = 0; w < words; w++) {
                more |= (now[w] & ~in[w]) != 0;
                in[w] |= now[w];
            }
            if (more) enqueue(queue, block->next.items[i]);
        }
    }
    free(now);
    free(owns);
}

/* ── Conflicts ───────────────────────────────────────────────────────── */

static bool overlap(const BorrowFlow* flow, const Op* a, const Op* b) {
    const int shared = a->length < b->length ? a->length : b->length;
    for (int i = 0; i < shared; i++) {
        const int left = flow->paths.items[a->path + i], right = flow->paths.items[b->path + i];
        if (left != right && left != BORROW_PATH_ANY && right != BORROW_PATH_ANY) return false;
    }
    return true;
}

static bool is_conflict(const BorrowFlow* flow, const Op* op, AccessKind access, const Op* loan) {
    if (loan->from != op->from || !overlap(flow, op, loan)) return false;
    switch (access) {
        case ACCESS_READ:
            return loan->kind == LOAN_MUT;
        case ACCESS_BORROW:
            return loan->kind == LOAN_MUT || op->kind == LOAN_MUT;
        case ACCESS_END:
            /* A slice keeps its array; see docs/architecture/memory-safety.md. */
            return loan->kind != LOAN_VIEW && loan->of_owner;
        default:
            /* What a borrowing variable refers to stays when the variable changes. */
            if (op->length == 0 && !loan->of_owner && loan->kind != LOAN_VIEW) return false;
            return loan->kind != LOAN_VIEW || op->length <= loan->length;
    }
}

/* ── Loans on their way ──────────────────────────────────────────────── */

/* A variable and which loans of the group it holds. */
typedef struct {
    int      var;
    uint64_t loans;
} Holding;

typedef struct {
    Holding* items;
    int      count;
    int      capacity;
} Holdings;

enum { GROUP = 64 };

/* Who holds which loan where. Going through the loans in groups needs room for one group
 * only, and each is followed no further than it lives. */
typedef struct {
    BorrowFlow*     flow;
    const uint64_t* live;    /* for each block */
    size_t          words;
    Queue*          queue;
    Op*             group[GROUP];
    int             count;
    uint64_t        kinds[LOAN_VIEW + 1]; /* which of the group are of a kind */
    uint64_t*       lent;    /* by variable: which of the group are of it */
    Holdings*       in;      /* by block, at its start */
    int*            last;    /* by block: the last operation that makes a loan of the group */
    Holdings        now;
    int*            index;   /* by variable: its place in `now`, or -1 */
    bool*           there;   /* by variable, for pass_on */
    bool            report;  /* or only find out which copies lend something on */
} Walk;

static uint64_t held_by(const Walk* walk, int var) {
    return var >= 0 && walk->index[var] >= 0 ? walk->now.items[walk->index[var]].loans : 0;
}

static void hold(Walk* walk, int var, uint64_t loans) {
    Holdings* now = &walk->now;
    const int at = walk->index[var];
    if (at >= 0 && loans) {
        now->items[at].loans = loans;
    } else if (at >= 0) {
        walk->index[var] = -1;
        now->items[at] = now->items[--now->count];
        if (at < now->count) walk->index[now->items[at].var] = at;
    } else if (loans) {
        const Holding holding = { var, loans };
        now->items = grow(now->items, &now->capacity, now->count, sizeof(Holding));
        walk->index[var] = now->count;
        now->items[now->count++] = holding;
    }
}

/* Keeps one conflict for each operation, and the same one whatever the order of groups. */
static void found(Op* op, AccessKind access, int loan, int holder) {
    if (op->conflict >= 0) {
        const bool was_through = op->access == ACCESS_THROUGH, is_through = access == ACCESS_THROUGH;
        if (was_through != is_through ? is_through
            : op->conflict < loan || (op->conflict == loan && op->conflict_holder <= holder))
            return;
    }
    op->conflict = loan;
    op->conflict_holder = holder;
    op->access = (uint8_t)access;
}

static void found_first(const Walk* walk, Op* op, AccessKind access, uint64_t loans, int holder) {
    for (int i = 0; i < walk->count; i++)
        if (loans >> i & 1) {
            found(op, access, walk->group[i]->loan, holder);
            return;
        }
}

static void check(const Walk* walk, Op* op) {
    uint64_t loans;
    if (op->from < 0) return;
    if (op->type == OP_ACCESS || op->lends) {
        const AccessKind access = op->type == OP_ACCESS ? (AccessKind)op->kind : ACCESS_BORROW;
        for (int i = 0; walk->lent[op->from] && i < walk->count; i++) {
            if (!is_conflict(walk->flow, op, access, walk->group[i])) continue;
            for (int n = 0; n < walk->now.count; n++)
                if (walk->now.items[n].loans >> i & 1)
                    found(op, access, walk->group[i]->loan, walk->now.items[n].var);
        }
    }
    /* A slice keeps its array wherever it goes. */
    loans = held_by(walk, op->from) & ~walk->kinds[LOAN_VIEW];
    if (op->type == OP_ESCAPE) found_first(walk, op, ACCESS_ESCAPE, loans, op->from);
    if (op->type == OP_THROUGH || (op->type == OP_LOAN && op->kind == LOAN_MUT))
        found_first(walk, op, ACCESS_THROUGH, loans & walk->kinds[LOAN_SHARED], op->from);
}

static void step(Walk* walk, Op* op, IntList* lending) {
    uint64_t loans = held_by(walk, op->from);
    if (walk->report) {
        check(walk, op);
    } else if (loans && op->type == OP_COPY && op->loan >= 0 && !op->lends) {
        /* A copy is a borrow only where there is an exclusive one to share. */
        op->lends = true;
        push(lending, op->loan);
    }
    switch (op->type) {
        case OP_KILL:
            hold(walk, op->to, 0);
            return;
        case OP_COPY:
        case OP_LOAN:
            for (int i = 0; op->lends && i < walk->count; i++)
                if (walk->group[i] == op) loans |= (uint64_t)1 << i;
            hold(walk, op->to, op->last_to ? 0 : loans);
            break;
        case OP_ACCESS:
            /* Loans of a variable are not of the value it gets now. */
            loans = walk->lent[op->from] & ~walk->kinds[LOAN_VIEW];
            if (op->kind != ACCESS_WRITE || op->length > 0 || !loans) return;
            for (int n = walk->now.count - 1; n >= 0; n--)
                hold(walk, walk->now.items[n].var, walk->now.items[n].loans & ~loans);
            return;
        default:
            break;
    }
    if (op->last_from && op->from >= 0) hold(walk, op->from, 0);
}

/* Adds what is held now to the start of block `next`, as far as it is live there. */
static void pass_on(Walk* walk, int next) {
    Holdings* in = &walk->in[next];
    const uint64_t* live = walk->live + (size_t)next * walk->words;
    const int known = in->count;
    int added = 0;
    bool more = false;
    for (int i = 0; i < known; i++) {
        const uint64_t loans = held_by(walk, in->items[i].var);
        more |= (loans & ~in->items[i].loans) != 0;
        in->items[i].loans |= loans;
        added += loans != 0;
    }
    if (added < walk->now.count)
        for (int i = 0; i < known; i++) walk->there[in->items[i].var] = true;
    for (int n = 0; added < walk->now.count && n < walk->now.count; n++) {
        const int var = walk->now.items[n].var;
        if (walk->there[var] || !has_bit(live, walk->flow->holder[var])) continue;
        in->items = grow(in->items, &in->capacity, in->count, sizeof(Holding));
        in->items[in->count++] = walk->now.items[n];
        more = true;
    }
    for (int i = 0; i < known; i++) walk->there[in->items[i].var] = false;
    if (more) enqueue(walk->queue, next);
}

static void follow_group(Walk* walk, const int* loans, int count, IntList* lending) {
    const LoanSite* sites = walk->flow->loans;
    memset(walk->kinds, 0, sizeof(walk->kinds));
    memset(walk->last, -1, (size_t)walk->flow->block_count * sizeof(int));
    for (int b = 0; b < walk->flow->block_count; b++) walk->in[b].count = 0;
    walk->count = count;
    for (int i = 0; i < count; i++) {
        const LoanSite* site = &sites[loans[i]];
        Op* op = &walk->flow->blocks[site->block].ops[site->index];
        walk->group[i] = op;
        walk->kinds[op->kind] |= (uint64_t)1 << i;
        walk->lent[op->from] |= (uint64_t)1 << i;
        if (!walk->flow->blocks[site->block].reached) continue;
        if (walk->last[site->block] < site->index) walk->last[site->block] = site->index;
        enqueue(walk->queue, site->block);
    }
    while (walk->queue->count > 0) {
        const int b = dequeue(walk->queue);
        Block* block = &walk->flow->blocks[b];
        for (int i = 0; i < walk->in[b].count; i++)
            hold(walk, walk->in[b].items[i].var, walk->in[b].items[i].loans);
        for (int i = 0; i < block->count && (walk->now.count > 0 || i <= walk->last[b]); i++)
            step(walk, &block->ops[i], lending);
        for (int i = 0; walk->now.count > 0 && i < block->next.count; i++)
            pass_on(walk, block->next.items[i]);
        while (walk->now.count > 0) hold(walk, walk->now.items[0].var, 0);
    }
    for (int i = 0; i < count; i++) walk->lent[walk->group[i]->from] = 0;
}

/* Also those that are added to the list on the way. */
static void follow_all(Walk* walk, const IntList* loans, IntList* lending) {
    int group[GROUP];
    for (int first = 0; first < loans->count; first += GROUP) {
        const int count = loans->count - first < GROUP ? loans->count - first : GROUP;
        /* The list may be `lending`, which moves when it grows. */
        memcpy(group, loans->items + first, (size_t)count * sizeof(int));
        follow_group(walk, group, count, lending);
    }
}

/* ── All of it ───────────────────────────────────────────────────────── */

static int report_all(const BorrowFlow* flow, BorrowReport report, void* context) {
    int count = 0;
    for (int b = 0; b < flow->block_count; b++)
        for (int i = 0; i < flow->blocks[b].count; i++) {
            const Op* op = &flow->blocks[b].ops[i];
            const Op* loan;
            if (op->conflict < 0) continue;
            loan = &flow->blocks[flow->loans[op->conflict].block].ops[flow->loans[op->conflict].index];
            count++;
            if (report) {
                const BorrowConflict conflict = { (AccessKind)op->access, (LoanKind)op->kind,
                                                  (LoanKind)loan->kind, op->at, loan->at, op->from,
                                                  loan->from, op->conflict_holder };
                report(context, &conflict);
            }
        }
    return count;
}

int borrow_flow_solve(BorrowFlow* flow, BorrowReport report, void* context) {
    const size_t blocks = (size_t)flow->block_count;
    int count = 0;
    find_holders(flow);
    if (flow->loan_count > 0) {
        Queue queue;
        const size_t words = ((size_t)flow->holder_count + 63) / 64;
        uint64_t* live;
        IntList loans = { 0 }, lending = { 0 };
        Walk walk = { 0 };
        init_queue(&queue, flow);
        reverse_queue(&queue);
        live = find_live(flow, &queue, words);
        reverse_queue(&queue);
        walk.flow = flow;
        walk.live = live;
        walk.words = words;
        walk.queue = &queue;
        walk.lent = zeroed((size_t)flow->var_count, sizeof(uint64_t));
        walk.in = zeroed(blocks, sizeof(Holdings));
        walk.last = zeroed(blocks, sizeof(int));
        walk.index = zeroed((size_t)flow->var_count, sizeof(int));
        walk.there = zeroed((size_t)flow->var_count, sizeof(bool));
        memset(walk.index, -1, (size_t)flow->var_count * sizeof(int));
        find_owners(flow, &queue, words);
        /* Exclusive loans first: copies of their holders are loans too. */
        for (int i = 0; flow->copies_may_lend && i < flow->loan_count; i++) {
            const Op* op = &flow->blocks[flow->loans[i].block].ops[flow->loans[i].index];
            if (op->type == OP_LOAN && op->kind == LOAN_MUT) push(&loans, i);
        }
        follow_all(&walk, &loans, &lending);
        follow_all(&walk, &lending, &lending);
        loans.count = 0;
        for (int i = 0; i < flow->loan_count; i++)
            if (flow->blocks[flow->loans[i].block].ops[flow->loans[i].index].lends) push(&loans, i);
        walk.report = true;
        follow_all(&walk, &loans, &lending);
        count = report_all(flow, report, context);
        for (size_t b = 0; b < blocks; b++) free(walk.in[b].items);
        free(walk.in);
        free(walk.last);
        free(walk.lent);
        free(walk.index);
        free(walk.there);
        free(walk.now.items);
        free(loans.items);
        free(lending.items);
        free(live);
        free_queue(&queue);
    }
    free(flow->loans);
    free(flow->holder);
    flow->loans = NULL;
    flow->holder = NULL;
    return count;
}
