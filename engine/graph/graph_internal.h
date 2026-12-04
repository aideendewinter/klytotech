/* Klytotech node graphs — internal structures shared by the graph_*.c files. */
#ifndef KLY_GRAPH_INTERNAL_H
#define KLY_GRAPH_INTERNAL_H

#include "kly/graph.h"
#include "kly/kdl.h"
#include "kly/log.h"
#include "kly/mem.h"

typedef struct NodeType {
    char *name, *title, *category;
    KlyTypeId props;
    KlyGraphPin *pins;          /* reflected + explicit pins; strings owned */
    uint32_t pin_count;
    KlyGraphPinsFn dynamic_pins;
    void *user;
    bool hidden;
} NodeType;

typedef struct PinType {
    char *name;
    uint32_t color;
} PinType;

typedef struct Conversion {
    char *from, *to;
    uint32_t node_type;
} Conversion;

typedef struct Rule {
    KlyGraphRuleFn fn;
    void *user;
} Rule;

struct KlyGraphType {
    KlyGraphRegistry *reg;
    KlyGraphTypeDesc desc;
    char *name;
    KlyVec(NodeType) nodes;
    KlyVec(PinType) pin_types;
    KlyVec(Conversion) conversions;
    KlyVec(Rule) rules;
    uint32_t live_graphs;
    uint32_t node_input, node_output, node_subgraph; /* built-in node type indices */
};

struct KlyGraphRegistry {
    KlyTypeRegistry *types;
    KlyVec(KlyGraphType *) graph_types;
    KlyTypeId port_type, subgraph_ref_type;
};

#define NODE_TYPE_UNKNOWN UINT32_MAX

/* Every item struct starts with its id, so sorted-by-id vectors share code. */
typedef struct Node {
    KlyGraphId id;
    uint32_t type;              /* node type index, or NODE_TYPE_UNKNOWN */
    char *type_name;
    KlyVec2 pos;
    KlyGraphId group;
    KlyGraphId origin;
    void *props;                /* instance of the node type's props struct */
    KlyKdlDoc *raw;             /* unknown type: its saved props, kept verbatim */
    /* Pin cache (rebuilt when the root's epoch changes); strings owned. */
    KlyGraphPinList pins;
    uint64_t pins_epoch;
} Node;

typedef struct Link {
    KlyGraphId id;
    KlyGraphId from, to;
    char *from_pin, *to_pin;
} Link;

typedef struct Comment {
    KlyGraphId id;
    char *text;
    KlyVec2 pos, size;
} Comment;

typedef struct Group {
    KlyGraphId id;
    char *title;
    uint32_t color;
    KlyVec2 pos, size;
} Group;

typedef struct Subgraph {
    KlyGraphId id;
    KlyGraph *graph;            /* owned by the root's all_subgraphs list */
    char *name;                 /* owned; setting the item names the graph (undoable rename) */
} Subgraph;

typedef enum ItemKind { ITEM_NODE, ITEM_LINK, ITEM_COMMENT, ITEM_GROUP, ITEM_SUBGRAPH, ITEM_KIND_COUNT } ItemKind;

typedef struct Item {
    ItemKind kind;
    union {
        Node node;
        Link link;
        Comment comment;
        Group group;
        Subgraph sub;
    };
} Item;

typedef struct Op {
    ItemKind kind;
    KlyGraphId id;
    bool has_before, has_after;
    Item before, after;
} Op;

typedef struct Txn {
    char *label;
    KlyVec(Op) ops;
} Txn;

typedef KlyVec(Txn) TxnVec;

struct KlyGraph {
    const KlyGraphType *type;
    KlyGraph *root;             /* self for a root graph */
    KlyGraphId sub_id;          /* subgraphs: id in the root */
    char *name;                 /* subgraphs: display name */
    KlyGraphId next_id;         /* root only: subgraphs draw ids from the root */
    uint64_t epoch;             /* root only: bumped on every change anywhere */
    KlyVec(Node) nodes;
    KlyVec(Link) links;
    KlyVec(Comment) comments;
    KlyVec(Group) groups;
    KlyVec(Subgraph) subs;
    KlyVec(KlyGraph *) all_subgraphs; /* root only: every subgraph ever created */
    TxnVec undo, redo;
    Txn open;
    int depth;
    bool recording;
};

/* graph_type.c */
const NodeType *graph_node_type(const KlyGraphType *t, uint32_t index);
uint32_t graph_find_node_type(const KlyGraphType *t, const char *name);
bool graph_pin_types_compatible(const KlyGraphType *t, const char *from, const char *to);
const Conversion *graph_find_conversion(const KlyGraphType *t, const char *from, const char *to);

/* graph.c */
KlyGraph *graph_new(const KlyGraphType *type, KlyGraph *root, bool recording);
KlyGraphId graph_alloc_id(KlyGraph *g);
void graph_bump_id(KlyGraph *g, KlyGraphId used);
/* Index of id in a sorted item vector, or UINT32_MAX. */
uint32_t graph_find(const KlyVecRaw *v, size_t elem_size, KlyGraphId id);
Node *graph_node_ptr(const KlyGraph *g, KlyGraphId id);
Link *graph_link_ptr(const KlyGraph *g, KlyGraphId id);
Group *graph_group_ptr(const KlyGraph *g, KlyGraphId id);
Subgraph *graph_sub_ptr(const KlyGraph *g, KlyGraphId id);
void graph_item_free(const KlyGraph *g, Item *it);
void graph_item_copy(const KlyGraph *g, Item *dst, const Item *src);
/* Sets (or removes, value == NULL) the live item; records an undo op when
 * the graph is recording. The value is copied. */
void graph_set_item(KlyGraph *g, ItemKind kind, KlyGraphId id, const Item *value);
/* A node initialised for a node type (props at defaults). */
void graph_node_init(const KlyGraph *g, Node *n, KlyGraphId id, uint32_t type, const char *type_name);
const KlyGraphPinList *graph_node_pins(const KlyGraph *g, const Node *n);
const KlyGraphPin *graph_find_pin(const KlyGraphPinList *pins, const char *name);
const KlyGraphPort *graph_port_props(const KlyGraph *g, const Node *n); /* NULL if not a port */

/* graph_io.c */
void graph_kdl_copy(KlyKdlDoc *doc, KlyKdlNode *parent, const KlyKdlNode *src);

#endif
