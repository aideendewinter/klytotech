/* Klytotech — node graph framework.
 *
 * The editor-side model behind every node graph (shader graphs, blend
 * trees, behavior trees, dialogue, quests). The runtime never interprets an
 * editor graph: a graph type's compile callback turns it into runtime data.
 *
 * Pieces:
 *   KlyGraphRegistry  graph types, registered by the engine or by editor
 *                     extensions (tagged with the extension's module id so
 *                     unloading the extension removes them).
 *   KlyGraphType      node set, pin types and colours, connection rules with
 *                     implicit conversion nodes, validation rules, compiler.
 *   KlyGraph          one graph asset (.kgraph): nodes, links, comments,
 *                     groups and subgraphs, with an undo/redo command stack.
 *   KlyGraphDebug     live-debug state ("node active", "pin value") reported
 *                     by the play process, keyed by node id.
 *
 * Node types from reflected structs. A node type may name a reflected
 * struct (`props`). Its fields map to pins by name:
 *   in_<name>   input pin <name>; the field holds the value used while the
 *               pin is unconnected (shown in the inspector, saved).
 *   out_<name>  output pin <name>; never saved (runtime data only).
 *   anything    a property, shown in the inspector and saved.
 * A field's pin type is its reflected type name ("f32", "i32", "vec3", or a
 * struct name), so a graph type registers pin types under those names.
 *
 * IDs. Every item (node, link, comment, group, subgraph) gets a 32-bit id
 * from a per-graph counter that is saved with the graph. IDs are never
 * reused, so links, live-debug reports and diffs stay stable. Saved files
 * list items by kind, then by id; only fields that differ from the node
 * type's defaults are written.
 *
 * Subgraphs belong to the root graph and share its id counter. A node of the
 * built-in type "graph.subgraph" instantiates one; its pins come from the
 * subgraph's "graph.input" / "graph.output" nodes. Compilers see a flattened
 * graph with subgraphs inlined (kly_graph_flatten).
 *
 * Editing. Every mutating call records an undoable command. Calls between
 * kly_graph_begin and kly_graph_end form a single command (a drag gesture,
 * a paste); repeated changes to one item inside a command coalesce.
 *
 * Graphs are not thread-safe; the editor owns them on one thread. */
#ifndef KLY_GRAPH_H
#define KLY_GRAPH_H

#include "base.h"
#include "math.h"
#include "mem.h"
#include "reflect.h"
#include "serial.h"

KLY_EXTERN_C_BEGIN

typedef uint32_t KlyGraphId;
#define KLY_GRAPH_ID_NONE 0u
typedef KlyVec(KlyGraphId) KlyGraphIdList;

typedef struct KlyGraphRegistry KlyGraphRegistry;
typedef struct KlyGraphType KlyGraphType;
typedef struct KlyGraph KlyGraph;

/* Pin type that connects to anything (reroutes, generic nodes). */
#define KLY_GRAPH_PIN_ANY "any"

/* Built-in node types, available in every graph type. */
#define KLY_GRAPH_NODE_INPUT "graph.input"       /* subgraph input port */
#define KLY_GRAPH_NODE_OUTPUT "graph.output"     /* subgraph output port */
#define KLY_GRAPH_NODE_SUBGRAPH "graph.subgraph" /* subgraph instance */

/* Props of graph.input / graph.output: the port's name and pin type. */
typedef struct KlyGraphPort {
    char *name;
    char *type;
} KlyGraphPort;
/* Props of graph.subgraph. */
typedef struct KlyGraphSubgraphRef {
    uint32_t subgraph;
} KlyGraphSubgraphRef;

/* ---- pins ---- */

typedef enum KlyGraphPinDir {
    KLY_GRAPH_PIN_IN,
    KLY_GRAPH_PIN_OUT,
} KlyGraphPinDir;

typedef struct KlyGraphPin {
    const char *name;
    const char *type;      /* pin type name */
    KlyGraphPinDir dir;
    bool multi;            /* inputs only: accepts several links (outputs always do) */
    bool required;         /* inputs only: validation error while unconnected */
    uint32_t field;        /* props field backing an in_/out_ pin, or UINT32_MAX */
} KlyGraphPin;

typedef KlyVec(KlyGraphPin) KlyGraphPinList;

/* Computes per-instance pins (pins that depend on the node's props or on
 * other assets). Push pins onto `out`; strings are copied by the caller. */
typedef void (*KlyGraphPinsFn)(const KlyGraph *g, KlyGraphId node, KlyGraphPinList *out, void *user);

/* ---- graph types ---- */

typedef struct KlyGraphNodeTypeDesc {
    const char *name;      /* unique within the graph type: "math.add" */
    const char *title;     /* display name; defaults to name */
    const char *category;  /* search-to-add grouping */
    KlyTypeId props;       /* reflected struct (see in_/out_ convention), or 0 */
    const KlyGraphPin *pins; /* explicit pins, appended after reflected ones */
    uint32_t pin_count;
    KlyGraphPinsFn dynamic_pins; /* appended after explicit pins */
    void *user;
    bool hidden;           /* not offered in search-to-add (conversion nodes) */
} KlyGraphNodeTypeDesc;

typedef enum KlyGraphSeverity {
    KLY_GRAPH_WARNING,
    KLY_GRAPH_ERROR,
} KlyGraphSeverity;

typedef struct KlyGraphDiag {
    KlyGraphId subgraph;   /* 0 = root graph */
    KlyGraphId node;       /* 0 = the graph as a whole */
    KlyGraphSeverity severity;
    char msg[160];
} KlyGraphDiag;
typedef KlyVec(KlyGraphDiag) KlyGraphDiagList;

/* Adds a diagnostic for a node of g (root or subgraph). */
void kly_graph_report(KlyGraphDiagList *out, const KlyGraph *g, KlyGraphId node, KlyGraphSeverity sev,
                      const char *fmt, ...) KLY_PRINTF(5, 6);
/* Diagnostics for one node at or above min severity (live error badges). */
uint32_t kly_graph_diag_count(const KlyGraphDiagList *l, KlyGraphId subgraph, KlyGraphId node,
                              KlyGraphSeverity min);

/* Validation rule: runs once for the root graph and once per subgraph. */
typedef void (*KlyGraphRuleFn)(const KlyGraph *g, KlyGraphDiagList *out, void *user);

typedef struct KlyGraphCompileCtx {
    const KlyGraph *graph;       /* flattened: no subgraph instances */
    const KlyGraph *source;      /* the graph being compiled */
    /* Nodes in dependency order (inputs before users; ties by id). For graph
     * types that allow cycles, nodes on cycles follow in id order. */
    const KlyGraphId *order;
    uint32_t order_count;
    KlyBinWriter *out;           /* runtime data */
    KlyGraphDiagList *diags;
    void *user;                  /* KlyGraphTypeDesc.user */
} KlyGraphCompileCtx;

typedef bool (*KlyGraphCompileFn)(KlyGraphCompileCtx *ctx);
/* Overrides pin type compatibility (default: equal names, or either is
 * KLY_GRAPH_PIN_ANY). Conversions are tried only when this says no. */
typedef bool (*KlyGraphCanConnectFn)(const KlyGraphType *t, const char *from_type, const char *to_type,
                                     void *user);

typedef struct KlyGraphTypeDesc {
    const char *name;            /* saved in .kgraph files: "math", "shader" */
    uint32_t version;
    bool allow_cycles;           /* default: connections that close a cycle are rejected */
    KlyGraphCompileFn compile;
    KlyGraphCanConnectFn can_connect;
    void *user;
    uint32_t module;             /* owner tag (editor extension id) */
} KlyGraphTypeDesc;

KlyGraphRegistry *kly_graph_registry_create(KlyTypeRegistry *types);
void kly_graph_registry_destroy(KlyGraphRegistry *reg);
KlyTypeRegistry *kly_graph_registry_types(const KlyGraphRegistry *reg);
/* NULL if the name is taken. */
KlyGraphType *kly_graph_type_register(KlyGraphRegistry *reg, const KlyGraphTypeDesc *desc);
const KlyGraphType *kly_graph_type_find(const KlyGraphRegistry *reg, const char *name);
/* Removes every graph type tagged with `module`. Types with live graphs are
 * kept (and logged); returns the number removed. */
uint32_t kly_graph_registry_remove_module(KlyGraphRegistry *reg, uint32_t module);

const char *kly_graph_type_name(const KlyGraphType *t);
bool kly_graph_type_add_pin_type(KlyGraphType *t, const char *name, uint32_t rgba);
/* Colour of a pin type (0xRRGGBBAA); grey for unknown types. */
uint32_t kly_graph_type_pin_color(const KlyGraphType *t, const char *name);
/* Fails on duplicate names, unknown props types or pin types. */
bool kly_graph_type_add_node(KlyGraphType *t, const KlyGraphNodeTypeDesc *desc);
/* Registers `node_type` (one input, one output) as the implicit conversion
 * inserted when connecting a `from` pin to a `to` pin. */
bool kly_graph_type_add_conversion(KlyGraphType *t, const char *from, const char *to, const char *node_type);
void kly_graph_type_add_rule(KlyGraphType *t, KlyGraphRuleFn fn, void *user);

/* Node set, in registration order (search-to-add). */
typedef struct KlyGraphNodeInfo {
    const char *name, *title, *category;
    KlyTypeId props;
    bool hidden;
    const KlyGraphPin *pins;     /* static pins (dynamic ones need an instance) */
    uint32_t pin_count;
} KlyGraphNodeInfo;
uint32_t kly_graph_type_node_count(const KlyGraphType *t);
bool kly_graph_type_node_info(const KlyGraphType *t, uint32_t index, KlyGraphNodeInfo *out);

/* ---- graphs ---- */

KlyGraph *kly_graph_create(const KlyGraphType *type);
void kly_graph_destroy(KlyGraph *g);
const KlyGraphType *kly_graph_get_type(const KlyGraph *g);
/* Root graph of a subgraph (itself for a root). */
const KlyGraph *kly_graph_root(const KlyGraph *g);
KlyGraphId kly_graph_subgraph_id(const KlyGraph *g); /* 0 for a root */

typedef struct KlyGraphNode {
    KlyGraphId id;
    const char *type;            /* node type name (kept even if unknown) */
    bool known;                  /* false if the graph type lacks this node type */
    KlyVec2 pos;
    KlyGraphId group;
    KlyTypeId props_type;
    const void *props;           /* NULL without props */
    KlyGraphId origin;           /* flattened graphs: subgraph instance it came from */
} KlyGraphNode;

typedef struct KlyGraphLink {
    KlyGraphId id;
    KlyGraphId from;
    const char *from_pin;
    KlyGraphId to;
    const char *to_pin;
} KlyGraphLink;

typedef struct KlyGraphComment {
    KlyGraphId id;
    const char *text;
    KlyVec2 pos, size;
} KlyGraphComment;

typedef struct KlyGraphGroup {
    KlyGraphId id;
    const char *title;
    uint32_t color;
    KlyVec2 pos, size;
} KlyGraphGroup;

/* Items are indexed in id order. Views stay valid until the next edit. */
uint32_t kly_graph_node_count(const KlyGraph *g);
KlyGraphNode kly_graph_node_at(const KlyGraph *g, uint32_t index);
bool kly_graph_node(const KlyGraph *g, KlyGraphId id, KlyGraphNode *out);
/* Resolved pins of a node instance (static + dynamic). */
uint32_t kly_graph_node_pins(const KlyGraph *g, KlyGraphId id, const KlyGraphPin **out);
const KlyGraphPin *kly_graph_node_pin(const KlyGraph *g, KlyGraphId id, const char *pin);

uint32_t kly_graph_link_count(const KlyGraph *g);
KlyGraphLink kly_graph_link_at(const KlyGraph *g, uint32_t index);
bool kly_graph_link(const KlyGraph *g, KlyGraphId id, KlyGraphLink *out);
/* Source of an input pin (first link by id); 0 if unconnected. */
KlyGraphId kly_graph_input_source(const KlyGraph *g, KlyGraphId node, const char *pin, const char **out_pin);

uint32_t kly_graph_comment_count(const KlyGraph *g);
KlyGraphComment kly_graph_comment_at(const KlyGraph *g, uint32_t index);
uint32_t kly_graph_group_count(const KlyGraph *g);
KlyGraphGroup kly_graph_group_at(const KlyGraph *g, uint32_t index);
bool kly_graph_group(const KlyGraph *g, KlyGraphId id, KlyGraphGroup *out);
uint32_t kly_graph_subgraph_count(const KlyGraph *g);
KlyGraph *kly_graph_subgraph_at(KlyGraph *g, uint32_t index);
KlyGraph *kly_graph_subgraph(KlyGraph *g, KlyGraphId id);
const char *kly_graph_subgraph_name(const KlyGraph *subgraph);
/* Renames a subgraph of g's root (undoable on the root). False for an
 * unknown subgraph, an empty name or one another subgraph has. */
bool kly_graph_rename_subgraph(KlyGraph *g, KlyGraphId subgraph, const char *name);

/* ---- editing (undoable) ---- */

void kly_graph_begin(KlyGraph *g, const char *label);
void kly_graph_end(KlyGraph *g);

/* Returns 0 for an unknown node type. Props start at the type's defaults. */
KlyGraphId kly_graph_add_node(KlyGraph *g, const char *type, KlyVec2 pos);
bool kly_graph_move_node(KlyGraph *g, KlyGraphId node, KlyVec2 pos);
/* Replaces the node's props with a deep copy of value. */
bool kly_graph_set_props(KlyGraph *g, KlyGraphId node, const void *value);
/* Removes any item by id; removing a node removes its links, removing a
 * group ungroups its members, removing a subgraph keeps its instances
 * (validation reports them). */
bool kly_graph_remove(KlyGraph *g, KlyGraphId id);

typedef enum KlyGraphConnectResult {
    KLY_GRAPH_CONNECTED,
    KLY_GRAPH_CONNECTED_CONVERTED, /* an implicit conversion node was inserted */
    KLY_GRAPH_ERR_NO_NODE,
    KLY_GRAPH_ERR_NO_PIN,
    KLY_GRAPH_ERR_DIRECTION,       /* from must be an output, to an input */
    KLY_GRAPH_ERR_TYPE,            /* incompatible and no conversion */
    KLY_GRAPH_ERR_CYCLE,
    KLY_GRAPH_ERR_DUPLICATE,
} KlyGraphConnectResult;

/* Checks a connection without changing the graph. */
KlyGraphConnectResult kly_graph_can_connect(const KlyGraph *g, KlyGraphId from, const char *from_pin,
                                            KlyGraphId to, const char *to_pin);
/* Connects an output to an input. A single-link input drops its previous
 * link. out_link (optional) receives the link that ends at `to`. */
KlyGraphConnectResult kly_graph_connect(KlyGraph *g, KlyGraphId from, const char *from_pin, KlyGraphId to,
                                        const char *to_pin, KlyGraphId *out_link);

KlyGraphId kly_graph_add_comment(KlyGraph *g, const char *text, KlyVec2 pos, KlyVec2 size);
KlyGraphId kly_graph_add_group(KlyGraph *g, const char *title, uint32_t color, KlyVec2 pos, KlyVec2 size,
                               const KlyGraphId *members, uint32_t member_count);
bool kly_graph_set_node_group(KlyGraph *g, KlyGraphId node, KlyGraphId group);
/* Moves a group and its member nodes by delta. */
bool kly_graph_move_group(KlyGraph *g, KlyGraphId group, KlyVec2 delta);
/* Adds an empty subgraph to the root graph; returns its id. */
KlyGraphId kly_graph_add_subgraph(KlyGraph *g, const char *name);
/* Adds an instance of a subgraph (a "graph.subgraph" node naming it). */
KlyGraphId kly_graph_add_instance(KlyGraph *g, KlyGraphId subgraph, KlyVec2 pos);

/* The concrete pin type of an output (a graph type's dynamic pins, e.g. a
 * shader graph's "vector"); NULL or "" = the pin's declared type. */
typedef const char *(*KlyGraphPinTypeFn)(void *user, const KlyGraph *g, KlyGraphId node, const char *pin);
/* Collapse to subgraph: moves `nodes` of g (ports excepted) into a new
 * subgraph of the root named `name` and puts an instance of it where they
 * were. Every link that entered the selection becomes an input port (one
 * per outside source pin) and every link that left it an output port (one
 * per inside source pin); the instance is wired to the same outside pins,
 * so the graph computes what it did. Port types are the sources' types
 * (`resolve` gives concrete ones for dynamic pins; may be NULL). One undo
 * step of g (when g is the root; inside a subgraph the new subgraph itself
 * stays, unused, on undo). Returns the subgraph id (0: nothing to collapse);
 * *out_instance gets the instance node. */
KlyGraphId kly_graph_collapse(KlyGraph *g, const KlyGraphId *nodes, uint32_t count, const char *name,
                              KlyGraphPinTypeFn resolve, void *user, KlyGraphId *out_instance);

bool kly_graph_undo(KlyGraph *g);
bool kly_graph_redo(KlyGraph *g);
bool kly_graph_can_undo(const KlyGraph *g);
bool kly_graph_can_redo(const KlyGraph *g);
const char *kly_graph_undo_label(const KlyGraph *g); /* NULL if nothing to undo */
void kly_graph_clear_history(KlyGraph *g);
/* The whole history, for listing it: count steps, oldest first; the first
 * `depth` are applied (undo takes them back), the rest undone (redo puts
 * them back). label(i) is step i's name. */
uint32_t kly_graph_history_count(const KlyGraph *g);
uint32_t kly_graph_history_depth(const KlyGraph *g);
const char *kly_graph_history_label(const KlyGraph *g, uint32_t i);

/* ---- .kgraph text ---- */

void kly_graph_save(const KlyGraph *g, KlyStrBuf *out);
bool kly_graph_save_file(const KlyGraph *g, const char *path);
/* Loads a graph of any type registered in reg. Unknown node types are kept
 * (and round-trip) but fail validation. Problems go to errors (optional). */
KlyGraph *kly_graph_load(const KlyGraphRegistry *reg, KlyStr text, KlyStrBuf *errors);
KlyGraph *kly_graph_load_file(const KlyGraphRegistry *reg, const char *path, KlyStrBuf *errors);

/* Copy/paste between graphs of the same type. Copy serialises the selected
 * nodes, comments and groups plus the links between selected nodes. Paste
 * assigns fresh ids, offsets positions, and is one undoable command; the
 * new item ids are appended to out_new (optional). Subgraph definitions are
 * not copied with their instances. */
void kly_graph_copy(const KlyGraph *g, const KlyGraphId *ids, uint32_t count, KlyStrBuf *out);
bool kly_graph_paste(KlyGraph *g, KlyStr text, KlyVec2 offset, KlyGraphIdList *out_new);

/* ---- validation and compilation ---- */

/* Built-in checks (unknown node types, dangling or mistyped links, required
 * inputs, over-connected inputs, cycles, missing or recursive subgraphs)
 * plus the type's rules, for the root and every subgraph. Diagnostics are
 * sorted by (subgraph, node), stable. Returns the error count. */
uint32_t kly_graph_validate(const KlyGraph *g, KlyGraphDiagList *out);

/* Inlines every subgraph instance (recursively) into a new graph with no
 * history. Inlined nodes get fresh ids and `origin` = the top-level
 * instance node they came from. NULL on missing or recursive subgraphs. */
KlyGraph *kly_graph_flatten(const KlyGraph *g, KlyGraphDiagList *diags);

typedef struct KlyGraphCompiled {
    KlyBinWriter data;           /* data.bytes holds the runtime data */
    KlyGraphDiagList diags;
    uint64_t hash;               /* kly_hash_bytes of data.bytes */
} KlyGraphCompiled;

/* Validates, flattens and runs the type's compiler. Same graph content,
 * same bytes, regardless of editing history or link order. */
bool kly_graph_compile(const KlyGraph *g, KlyGraphCompiled *out);
void kly_graph_compiled_free(KlyGraphCompiled *c);

/* ---- live debugging ----
 * The play process reports node activations and pin values per frame;
 * the editor applies them here and draws highlights and value badges. */

typedef enum KlyGraphValueKind {
    KLY_GRAPH_VALUE_NONE,
    KLY_GRAPH_VALUE_BOOL,
    KLY_GRAPH_VALUE_INT,
    KLY_GRAPH_VALUE_FLOAT,
    KLY_GRAPH_VALUE_VEC4,
} KlyGraphValueKind;

typedef struct KlyGraphValue {
    KlyGraphValueKind kind;
    int64_t i;                   /* bool, int */
    float f[4];                  /* float (f[0]), vec4 */
} KlyGraphValue;

typedef struct KlyGraphDebugReport {
    uint64_t frame;
    KlyGraphId node;
    const char *pin;             /* NULL: "node active" report */
    KlyGraphValue value;
} KlyGraphDebugReport;

typedef struct KlyGraphDebug KlyGraphDebug;

KlyGraphDebug *kly_graph_debug_create(void);
void kly_graph_debug_destroy(KlyGraphDebug *d);
void kly_graph_debug_clear(KlyGraphDebug *d);
void kly_graph_debug_apply(KlyGraphDebug *d, const KlyGraphDebugReport *r);
/* Latest frame any report arrived for. */
uint64_t kly_graph_debug_frame(const KlyGraphDebug *d);
/* Active within the last `frames` frames (0 = in the latest frame). */
bool kly_graph_debug_active(const KlyGraphDebug *d, KlyGraphId node, uint64_t frames);
uint64_t kly_graph_debug_hits(const KlyGraphDebug *d, KlyGraphId node);
bool kly_graph_debug_pin(const KlyGraphDebug *d, KlyGraphId node, const char *pin, KlyGraphValue *out);

/* Wire format for the IPC channel (little-endian, versioned). */
void kly_graph_debug_encode(const KlyGraphDebugReport *reports, uint32_t count, KlyBinWriter *w);
/* Applies every report in the buffer; false on malformed data. */
bool kly_graph_debug_decode(KlyGraphDebug *d, const void *data, size_t size);

KLY_EXTERN_C_END

#endif
