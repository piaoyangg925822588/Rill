#include "rill.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define DESIGN_WIDTH 100
#define DESIGN_HEIGHT 30

static const char *const EXAMPLES[][2] = {
    {
        "ค่าเฉลี่ยเคลื่อนที่",
        "# ริล · ค่าเฉลี่ยเคลื่อนที่สามจุด\n"
        "# หน้าต่าง 3 เปลี่ยนสตรีมเป็นแถบเลื่อน และ เฉลี่ย ยุบแต่ละแถบ\n"
        "สตรีม อุณหภูมิ = 12, 15, 11, 18, 20, 17, 14\n"
        "หน้าต่าง 3\n"
        "เฉลี่ย\n"
        "แสดง\n"
    },
    {
        "กรองแล้วขยาย",
        "# ริล · เก็บเฉพาะค่าที่แรง แล้วขยายขนาด\n"
        "สตรีม ค่าที่อ่านได้ = 3, 8, 12, 5, 20, 7, 15\n"
        "กรอง ค่า >= 8\n"
        "แปลง ค่า * 10\n"
        "แสดง\n"
    },
    {
        "นับความยาวก้อน",
        "# ริล · นับความยาวของแต่ละก้อน\n"
        "# ก้อน 3 แบ่งสตรีมเป็นบล็อกไม่ทับกัน (ก้อนสุดท้ายอาจสั้นกว่า)\n"
        "สตรีม ค่าที่อ่านได้ = 4, 9, 2, 7, 5, 1, 8, 6, 3\n"
        "ก้อน 3\n"
        "แปลง ความยาว(ค่า)\n"
        "แสดง\n"
        "นับ\n"
        "แสดง\n"
    },
    {
        "สตรีมตั้งชื่อ",
        "# ริล · สตรีมตั้งชื่อ ตัวแปร สตริง และการรวบรวม\n"
        "กำหนด มาตราส่วน = 2\n"
        "สตรีม ต่ำ = 2, 4, 6\n"
        "จาก ต่ำ\n"
        "แปลง ค่า * มาตราส่วน\n"
        "รวบรวม\n"
        "แสดง\n"
        "\n"
        "สตรีม คำ = \"ริล\", \"สตรีม\", \"การไหล\"\n"
        "จาก คำ\n"
        "แปลง ข้อความ(ความยาว(ค่า)) + \" ตัวอักษร\"\n"
        "แสดง\n"
    }
};

/* ------------------------------------------------------------------------- */
/* Palette                                                                    */
/* ------------------------------------------------------------------------- */

typedef struct {
    const char *name;
    int index;
} PaletteEntry;

static const PaletteEntry PALETTE[] = {
    {"พื้น", 234},
    {"แผง", 235},
    {"แผงสว่าง", 236},
    {"กรอบ", 30},
    {"เน้น", 79},
    {"เน้นหม่น", 36},
    {"ข้อความ", 252},
    {"มืด", 245},
    {"เตือน", 203},
    {"สำเร็จ", 84},
    {"ทอง", 221},
    {"มรกต", 49}
};

#define PALETTE_COUNT (sizeof(PALETTE) / sizeof(PALETTE[0]))

static int palette_index(const char *name) {
    size_t i;
    if (!name) {
        return -1;
    }
    for (i = 0; i < PALETTE_COUNT; i++) {
        if (strcmp(PALETTE[i].name, name) == 0) {
            return PALETTE[i].index;
        }
    }
    return -1;
}

/* ------------------------------------------------------------------------- */
/* Layout tree                                                                */
/* ------------------------------------------------------------------------- */

typedef enum {
    DIM_CELLS,
    DIM_PERCENT,
    DIM_PERCENT_MINUS
} DimKind;

typedef struct {
    DimKind kind;
    int n;
    double pct;
    int delta;
} Dim;

static Dim cells(int n) {
    Dim d;
    d.kind = DIM_CELLS;
    d.n = n;
    d.pct = 0.0;
    d.delta = 0;
    return d;
}

static Dim pct(double p) {
    Dim d;
    d.kind = DIM_PERCENT;
    d.n = 0;
    d.pct = p;
    d.delta = 0;
    return d;
}

static Dim pct_minus(double p, int delta) {
    Dim d;
    d.kind = DIM_PERCENT_MINUS;
    d.n = 0;
    d.pct = p;
    d.delta = delta;
    return d;
}

typedef enum {
    ALIGN_LEFT,
    ALIGN_CENTER,
    ALIGN_RIGHT
} Align;

typedef enum {
    COND_NONE,
    COND_VIEW,
    COND_HELP
} CondKind;

typedef struct {
    CondKind kind;
    const char *view;
} Cond;

typedef struct Node Node;

struct Node {
    const char *kind;
    const char *title;
    Dim x;
    Dim y;
    bool has_w;
    bool has_h;
    Dim w;
    Dim h;
    const char *fill;
    const char *border;
    const char *fg;
    bool bold;
    bool inverse;
    Align align;
    const char *bind;
    const char *action;
    const char *view;
    const char *mode;
    Cond cond;
    Node **children;
    size_t child_count;
    size_t child_cap;
};

typedef struct {
    Arena arena;
    Node *root;
} Tree;

static Node *node_new(Tree *tree, const char *kind, const char *title) {
    Node *n = arena_alloc(&tree->arena, sizeof(Node));
    n->kind = kind;
    n->title = title ? title : "";
    n->x = cells(0);
    n->y = cells(0);
    n->align = ALIGN_LEFT;
    n->cond.kind = COND_NONE;
    return n;
}

static void node_add(Tree *tree, Node *parent, Node *child) {
    if (parent->child_count == parent->child_cap) {
        size_t cap = parent->child_cap ? parent->child_cap * 2 : 4;
        Node **children = arena_alloc(&tree->arena, cap * sizeof(Node *));
        if (parent->child_count) {
            memcpy(children, parent->children,
                   parent->child_count * sizeof(Node *));
        }
        parent->children = children;
        parent->child_cap = cap;
    }
    parent->children[parent->child_count++] = child;
}

static Node *node_at(Node *n, Dim x, Dim y) {
    n->x = x;
    n->y = y;
    return n;
}

static Node *node_size(Node *n, Dim w, Dim h) {
    n->has_w = true;
    n->has_h = true;
    n->w = w;
    n->h = h;
    return n;
}

static Node *node_fill(Node *n, const char *fill) {
    n->fill = fill;
    return n;
}

static Node *node_border(Node *n, const char *border) {
    n->border = border;
    return n;
}

static Node *node_fg(Node *n, const char *fg) {
    n->fg = fg;
    return n;
}

static Node *node_bold(Node *n) {
    n->bold = true;
    return n;
}

static Node *node_right(Node *n) {
    n->align = ALIGN_RIGHT;
    return n;
}

static Node *node_bind(Node *n, const char *key) {
    n->bind = key;
    return n;
}

static Node *node_action(Node *n, const char *action) {
    n->action = action;
    return n;
}

static Node *node_view(Node *n, const char *view) {
    n->view = view;
    return n;
}

static Node *node_mode(Node *n, const char *mode) {
    n->mode = mode;
    return n;
}

static Node *win_node(Tree *tree, const char *title) {
    return node_new(tree, "หน้าต่าง", title);
}

static Node *text_node(Tree *tree, const char *title) {
    return node_new(tree, "ข้อความ", title);
}

static Node *tab_node(Tree *tree, const char *title, const char *view) {
    return node_view(node_new(tree, "แท็บ", title), view);
}

static Node *button_node(Tree *tree, const char *title, const char *action) {
    return node_action(node_new(tree, "ปุ่ม", title), action);
}

static Node *chip_node(Tree *tree, const char *title, const char *action) {
    return node_action(node_new(tree, "ชิป", title), action);
}

static Node *light_node(Tree *tree) {
    return node_new(tree, "ไฟ", "");
}

static Node *rule_node(Tree *tree) {
    return node_new(tree, "เส้น", "");
}

static Node *when_view_node(Tree *tree, const char *view) {
    Node *n = node_new(tree, "เมื่อ", "");
    n->cond.kind = COND_VIEW;
    n->cond.view = view;
    return n;
}

static Node *when_help_node(Tree *tree) {
    Node *n = node_new(tree, "เมื่อ", "");
    n->cond.kind = COND_HELP;
    return n;
}

static Node *plain_node(Tree *tree, const char *kind) {
    return node_new(tree, kind, "");
}

static void add_text(Tree *tree, Node *parent, const char *title, Dim x,
                     Dim y, const char *fg, bool bold, bool right) {
    Node *n = text_node(tree, title);
    node_at(n, x, y);
    if (fg) {
        node_fg(n, fg);
    }
    if (bold) {
        node_bold(n);
    }
    if (right) {
        node_right(n);
    }
    node_add(tree, parent, n);
}

static void build_ui(Tree *tree) {
    Node *root;
    Node *bar;
    Node *n;
    Node *workspace;
    Node *panel;
    Node *when;

    arena_init(&tree->arena);
    root = node_new(tree, "ผัง", "ริล สตรีม");
    tree->root = root;

    /* Title bar */
    bar = win_node(tree, "แถบชื่อ");
    node_at(bar, cells(0), cells(0));
    node_size(bar, pct(100.0), cells(1));
    node_fill(bar, "แผง");
    node_add(tree, root, bar);
    add_text(tree, bar, "≈ ริล สตรีม", cells(1), cells(0), "เน้น", true, false);
    add_text(tree, bar, "เวิร์กเบนช์สตรีม · เทอร์มินัล", cells(14), cells(0),
             "มืด", false, false);
    add_text(tree, bar, "127.0.0.1:8125 · TUI", cells(1), cells(0), "มืด",
             false, true);

    /* Address bar */
    bar = win_node(tree, "แถบที่อยู่");
    node_at(bar, cells(0), cells(1));
    node_size(bar, pct(100.0), cells(1));
    node_fill(bar, "แผง");
    node_add(tree, root, bar);
    add_text(tree, bar, "● rill://stream", cells(1), cells(0), "สำเร็จ", false,
             false);
    n = light_node(tree);
    node_at(n, cells(22), cells(0));
    node_fg(n, "สำเร็จ");
    node_add(tree, bar, n);
    n = text_node(tree, "ว่าง");
    node_at(n, cells(24), cells(0));
    node_fg(n, "มืด");
    node_bind(n, "สถานะไหล");
    node_add(tree, bar, n);
    add_text(tree, bar, "TUI · มาตรฐานเท่านั้น", cells(1), cells(0), "มืด",
             false, true);

    /* Tab bar */
    bar = win_node(tree, "แถบแท็บ");
    node_at(bar, cells(0), cells(2));
    node_size(bar, pct(100.0), cells(1));
    node_fill(bar, "แผง");
    node_add(tree, root, bar);
    n = tab_node(tree, "〜 การไหล", "การไหล");
    node_at(n, cells(1), cells(0));
    node_add(tree, bar, n);
    n = tab_node(tree, "◫ ร่องรอย", "ร่องรอย");
    node_at(n, cells(16), cells(0));
    node_add(tree, bar, n);
    n = button_node(tree, "≈ เรียกใช้", "เรียกใช้");
    node_at(n, cells(31), cells(0));
    node_add(tree, bar, n);
    n = button_node(tree, "ล้าง", "ล้าง");
    node_at(n, cells(46), cells(0));
    node_add(tree, bar, n);
    n = button_node(tree, "ช่วยเหลือ", "ช่วยเหลือ");
    node_at(n, cells(54), cells(0));
    node_add(tree, bar, n);

    /* Example chips */
    bar = win_node(tree, "แถบตัวอย่าง");
    node_at(bar, cells(0), cells(3));
    node_size(bar, pct(100.0), cells(1));
    node_fill(bar, "แผง");
    node_add(tree, root, bar);
    add_text(tree, bar, "ตัวอย่าง:", cells(1), cells(0), "มืด", false, false);
    n = chip_node(tree, "1 ค่าเฉลี่ย", "ตัวอย่าง 1");
    node_at(n, cells(10), cells(0));
    node_add(tree, bar, n);
    n = chip_node(tree, "2 กรอง", "ตัวอย่าง 2");
    node_at(n, cells(25), cells(0));
    node_add(tree, bar, n);
    n = chip_node(tree, "3 ก้อน", "ตัวอย่าง 3");
    node_at(n, cells(36), cells(0));
    node_add(tree, bar, n);
    n = chip_node(tree, "4 ชื่อ", "ตัวอย่าง 4");
    node_at(n, cells(47), cells(0));
    node_add(tree, bar, n);
    add_text(tree, bar, "แก้ไข → พิมพ์โค้ด → :จบ", cells(1), cells(0), "ทอง",
             false, true);

    n = rule_node(tree);
    node_at(n, cells(0), cells(4));
    node_size(n, pct(100.0), cells(1));
    node_fill(n, "กรอบ");
    node_add(tree, root, n);

    /* Workspace */
    workspace = win_node(tree, "พื้นที่ทำงาน");
    node_at(workspace, cells(0), cells(5));
    node_size(workspace, pct(100.0), pct_minus(100.0, 8));
    node_add(tree, root, workspace);

    panel = win_node(tree, "แผงสตรีม");
    node_at(panel, cells(0), cells(0));
    node_size(panel, pct(24.0), pct(100.0));
    node_fill(panel, "แผง");
    node_border(panel, "กรอบ");
    node_add(tree, workspace, panel);
    n = text_node(tree, "0");
    node_at(n, cells(0), cells(0));
    node_fg(n, "เน้น");
    node_bold(n);
    node_bind(n, "จำนวนสตรีม");
    node_add(tree, panel, n);
    add_text(tree, panel, "ค่าในสตรีม", cells(1), cells(0), "มืด", false, true);
    n = plain_node(tree, "รายการสตรีม");
    node_at(n, cells(0), cells(2));
    node_size(n, pct(100.0), cells(11));
    node_add(tree, panel, n);
    n = rule_node(tree);
    node_at(n, cells(0), cells(13));
    node_size(n, pct(100.0), cells(1));
    node_fill(n, "กรอบ");
    node_add(tree, panel, n);
    add_text(tree, panel, "สถานะการไหล", cells(0), cells(15), "มืด", false,
             false);
    n = text_node(tree, "—");
    node_at(n, cells(0), cells(16));
    node_fg(n, "เน้น");
    node_bind(n, "สถานะไหล");
    node_add(tree, panel, n);
    add_text(tree, panel, "หน้าต่าง N · ก้อน N", cells(0), cells(18), "ข้อความ",
             false, false);
    add_text(tree, panel, "ยุบด้วย รวม / เฉลี่ย", cells(0), cells(19), "มืด",
             false, false);

    when = when_view_node(tree, "การไหล");
    node_add(tree, workspace, when);
    panel = win_node(tree, "แผงแก้ไข");
    node_at(panel, pct(24.0), cells(0));
    node_size(panel, pct(50.0), pct(58.0));
    node_fill(panel, "แผง");
    node_border(panel, "กรอบ");
    node_add(tree, when, panel);
    n = plain_node(tree, "ตัวแก้ไข");
    node_at(n, cells(0), cells(0));
    node_size(n, pct(100.0), pct(100.0));
    node_add(tree, panel, n);
    panel = win_node(tree, "แผงผลลัพธ์");
    node_at(panel, pct(24.0), pct(58.0));
    node_size(panel, pct(50.0), pct(42.0));
    node_fill(panel, "แผง");
    node_border(panel, "กรอบ");
    node_add(tree, when, panel);
    n = plain_node(tree, "ผลลัพธ์");
    node_at(n, cells(0), cells(0));
    node_size(n, pct(100.0), pct(100.0));
    node_add(tree, panel, n);

    when = when_view_node(tree, "ร่องรอย");
    node_add(tree, workspace, when);
    panel = win_node(tree, "แผงร่องรอย");
    node_at(panel, pct(24.0), cells(0));
    node_size(panel, pct(50.0), pct(100.0));
    node_fill(panel, "แผง");
    node_border(panel, "กรอบ");
    node_add(tree, when, panel);
    n = plain_node(tree, "เส้นเวลา");
    node_at(n, cells(0), cells(0));
    node_size(n, pct(100.0), cells(11));
    node_mode(n, "ร่องรอย");
    node_add(tree, panel, n);
    n = rule_node(tree);
    node_at(n, cells(0), cells(11));
    node_size(n, pct(100.0), cells(1));
    node_fill(n, "กรอบ");
    node_add(tree, panel, n);
    n = plain_node(tree, "ผลลัพธ์");
    node_at(n, cells(0), cells(12));
    node_size(n, pct(100.0), cells(8));
    node_add(tree, panel, n);

    panel = win_node(tree, "แผงการไหล");
    node_at(panel, pct(74.0), cells(0));
    node_size(panel, pct(26.0), pct(100.0));
    node_fill(panel, "แผง");
    node_border(panel, "กรอบ");
    node_add(tree, workspace, panel);
    n = plain_node(tree, "เส้นเวลา");
    node_at(n, cells(0), cells(0));
    node_size(n, pct(100.0), cells(11));
    node_mode(n, "การไหล");
    node_add(tree, panel, n);
    n = rule_node(tree);
    node_at(n, cells(0), cells(11));
    node_size(n, pct(100.0), cells(1));
    node_fill(n, "กรอบ");
    node_add(tree, panel, n);
    add_text(tree, panel, "คำสั่ง", cells(0), cells(12), "มืด", true, false);
    add_text(tree, panel, "เรียกใช้", cells(0), cells(13), "เน้น", false, false);
    add_text(tree, panel, "ตัวอย่าง N", cells(0), cells(14), "ข้อความ", false,
             false);
    add_text(tree, panel, "แก้ไข … :จบ", cells(0), cells(15), "ข้อความ", false,
             false);
    add_text(tree, panel, "ล้าง", cells(0), cells(16), "ข้อความ", false, false);
    add_text(tree, panel, "ช่วยเหลือ", cells(0), cells(17), "ข้อความ", false,
             false);
    add_text(tree, panel, "มุมมอง การไหล|ร่องรอย", cells(0), cells(18), "ข้อความ",
             false, false);
    add_text(tree, panel, "ออก", cells(0), cells(19), "ข้อความ", false, false);

    n = rule_node(tree);
    node_at(n, cells(0), pct_minus(100.0, 3));
    node_size(n, pct(100.0), cells(1));
    node_fill(n, "กรอบ");
    node_add(tree, root, n);

    bar = win_node(tree, "แถบสถานะ");
    node_at(bar, cells(0), pct_minus(100.0, 2));
    node_size(bar, pct(100.0), cells(1));
    node_fill(bar, "แผง");
    node_add(tree, root, bar);
    n = light_node(tree);
    node_at(n, cells(0), cells(0));
    node_fg(n, "สำเร็จ");
    node_add(tree, bar, n);
    n = text_node(tree, "พร้อม · เรียกใช้ เพื่อรัน");
    node_at(n, cells(2), cells(0));
    node_fg(n, "ข้อความ");
    node_bind(n, "สถานะ");
    node_add(tree, bar, n);
    add_text(tree, bar, "ริล 1.0 · TUI", cells(1), cells(0), "มืด", false, true);

    bar = win_node(tree, "รับคำสั่ง");
    node_at(bar, cells(0), pct_minus(100.0, 1));
    node_size(bar, pct(100.0), cells(1));
    node_fill(bar, "แผงสว่าง");
    node_add(tree, root, bar);
    n = plain_node(tree, "รับคำสั่ง");
    node_at(n, cells(1), cells(0));
    node_add(tree, bar, n);

    when = when_help_node(tree);
    node_add(tree, root, when);
    panel = win_node(tree, "ช่วยเหลือ · คำสั่ง");
    node_at(panel, pct(18.0), pct(15.0));
    node_size(panel, pct(64.0), pct(70.0));
    node_fill(panel, "แผงสว่าง");
    node_border(panel, "เน้น");
    node_add(tree, when, panel);
    add_text(tree, panel, "คำสั่งเทอร์มินัล (ภาษาไทย)", cells(1), cells(0),
             "เน้น", true, false);
    add_text(tree, panel, "เรียกใช้          รันโค้ดปัจจุบันแล้วแสดงผลลัพธ์",
             cells(1), cells(2), "ข้อความ", false, false);
    add_text(tree, panel, "ตัวอย่าง N       โหลดตัวอย่าง 1–4 แล้วรัน", cells(1),
             cells(4), "ข้อความ", false, false);
    add_text(tree, panel, "แก้ไข            พิมพ์หลายบรรทัด ปิดด้วย :จบ", cells(1),
             cells(6), "ข้อความ", false, false);
    add_text(tree, panel, "ล้าง             ล้างโค้ดและผลลัพธ์", cells(1),
             cells(8), "ข้อความ", false, false);
    add_text(tree, panel, "มุมมอง การไหล   สลับไปแผงแก้ไข", cells(1), cells(10),
             "ข้อความ", false, false);
    add_text(tree, panel, "มุมมอง ร่องรอย  สลับไปเส้นเวลาเต็ม", cells(1),
             cells(11), "ข้อความ", false, false);
    add_text(tree, panel, "ช่วยเหลือ        เปิด/ปิดแผงนี้", cells(1), cells(13),
             "ข้อความ", false, false);
    add_text(tree, panel, "ออก              ออกจาก TUI", cells(1), cells(15),
             "ข้อความ", false, false);
    add_text(tree, panel, "Ctrl-C ออกได้ทันที (ไม่ใช้ raw mode)", cells(1),
             cells(17), "มืด", false, false);
    add_text(tree, panel, "พิมพ์คำสั่งใดเพื่อปิด", cells(1), cells(18), "ทอง",
             false, false);
}

/* ------------------------------------------------------------------------- */
/* Plain-text layout summary (GET /api/ui)                                    */
/* ------------------------------------------------------------------------- */

static void dim_text(Dim dim, char *out, size_t size) {
    switch (dim.kind) {
    case DIM_CELLS:
        snprintf(out, size, "%d", dim.n);
        break;
    case DIM_PERCENT:
        snprintf(out, size, "%.15g%%", dim.pct);
        break;
    case DIM_PERCENT_MINUS:
        if (dim.delta >= 0) {
            snprintf(out, size, "%.15g%%-%d", dim.pct, dim.delta);
        } else {
            snprintf(out, size, "%.15g%%+%d", dim.pct, -dim.delta);
        }
        break;
    }
}

static void summary_node(const Node *node, size_t depth, StrBuf *out) {
    size_t i;
    char x[64];
    char y[64];
    char w[64];
    char h[64];

    for (i = 0; i < depth; i++) {
        sb_puts(out, "  ");
    }
    if (strcmp(node->kind, "เมื่อ") == 0) {
        if (node->cond.kind == COND_VIEW) {
            sb_printf(out, "when view \"%s\"\n", node->cond.view);
        } else if (node->cond.kind == COND_HELP) {
            sb_puts(out, "when help\n");
        } else {
            sb_puts(out, "when\n");
        }
    } else {
        sb_printf(out, "- %s", node->kind);
        if (node->title[0] != '\0') {
            sb_printf(out, " \"%s\"", node->title);
        }
        dim_text(node->x, x, sizeof(x));
        dim_text(node->y, y, sizeof(y));
        sb_printf(out, " @(%s,%s)", x, y);
        if (node->has_w && node->has_h) {
            dim_text(node->w, w, sizeof(w));
            dim_text(node->h, h, sizeof(h));
            sb_printf(out, " size %sx%s", w, h);
        }
        if (node->fill) {
            sb_printf(out, " fill %s", node->fill);
        }
        if (node->border) {
            sb_printf(out, " border %s", node->border);
        }
        if (node->fg) {
            sb_printf(out, " fg %s", node->fg);
        }
        if (node->bold) {
            sb_puts(out, " bold");
        }
        if (node->inverse) {
            sb_puts(out, " inverse");
        }
        if (node->align == ALIGN_CENTER) {
            sb_puts(out, " align center");
        } else if (node->align == ALIGN_RIGHT) {
            sb_puts(out, " align right");
        }
        if (node->bind) {
            sb_printf(out, " bind %s", node->bind);
        }
        if (node->action) {
            sb_printf(out, " action \"%s\"", node->action);
        }
        if (node->view) {
            sb_printf(out, " view %s", node->view);
        }
        if (node->mode) {
            sb_printf(out, " mode %s", node->mode);
        }
        sb_putc(out, '\n');
    }
    for (i = 0; i < node->child_count; i++) {
        summary_node(node->children[i], depth + 1, out);
    }
}

static int palette_cmp(const void *a, const void *b) {
    const PaletteEntry *const *pa = a;
    const PaletteEntry *const *pb = b;
    return strcmp((*pa)->name, (*pb)->name);
}

char *tui_ui_summary(void) {
    Tree tree;
    StrBuf out;
    const PaletteEntry *sorted[PALETTE_COUNT];
    size_t i;

    build_ui(&tree);
    sb_init(&out);
    sb_puts(&out, "Rill Stream TUI summary\n");
    sb_puts(&out, "design: 100x30 cells\n");
    for (i = 0; i < PALETTE_COUNT; i++) {
        sorted[i] = &PALETTE[i];
    }
    qsort(sorted, PALETTE_COUNT, sizeof(sorted[0]), palette_cmp);
    sb_puts(&out, "palette:");
    for (i = 0; i < PALETTE_COUNT; i++) {
        sb_printf(&out, " %s=%d", sorted[i]->name, sorted[i]->index);
    }
    sb_putc(&out, '\n');
    summary_node(tree.root, 0, &out);
    sb_puts(&out, "views: การไหล, ร่องรอย\n");
    sb_puts(&out, "overlay: วิธีใช้\n");
    sb_puts(&out, "components: ตัวแก้ไข, ผลลัพธ์, รายการสตรีม, เส้นเวลา, รับคำสั่ง\n");
    sb_puts(&out, "commands: เรียกใช้, ตัวอย่าง N, แก้ไข, ล้าง, ช่วยเหลือ, มุมมอง, ออก\n");
    arena_free(&tree.arena);
    return sb_detach(&out);
}

/* ------------------------------------------------------------------------- */
/* Geometry                                                                   */
/* ------------------------------------------------------------------------- */

typedef struct {
    int x;
    int y;
    int w;
    int h;
} Rect;

static int resolve_dim(Dim dim, int base) {
    double scaled;
    switch (dim.kind) {
    case DIM_CELLS:
        return dim.n;
    case DIM_PERCENT:
        scaled = ((double)base) * dim.pct / 100.0;
        return (int)round(scaled);
    case DIM_PERCENT_MINUS:
        scaled = ((double)base) * dim.pct / 100.0;
        return (int)round(scaled) - dim.delta;
    }
    return 0;
}

static Rect rect_inset(Rect r, int n) {
    Rect out;
    out.x = r.x + n;
    out.y = r.y + n;
    out.w = r.w - 2 * n;
    out.h = r.h - 2 * n;
    return out;
}

static bool rect_is_empty(Rect r) {
    return r.w <= 0 || r.h <= 0;
}

/* ------------------------------------------------------------------------- */
/* Character cell grid                                                        */
/* ------------------------------------------------------------------------- */

typedef struct {
    int fg;
    int bg;
    bool bold;
    bool reverse;
} Style;

static Style style_make(int fg, int bg, bool bold, bool reverse) {
    Style s;
    s.fg = fg;
    s.bg = bg;
    s.bold = bold;
    s.reverse = reverse;
    return s;
}

static Style style_default(void) {
    return style_make(-1, -1, false, false);
}

static bool style_equal(Style a, Style b) {
    return a.fg == b.fg && a.bg == b.bg && a.bold == b.bold &&
           a.reverse == b.reverse;
}

typedef struct {
    char *text;
    Style style;
    bool cont;
} Cell;

typedef struct {
    int w;
    int h;
    Cell *cells;
} Grid;

static Grid *grid_new(int w, int h) {
    Grid *g = xcalloc(1, sizeof(Grid));
    int i;
    if (w < 1) {
        w = 1;
    }
    if (h < 1) {
        h = 1;
    }
    g->w = w;
    g->h = h;
    g->cells = xcalloc((size_t)w * (size_t)h, sizeof(Cell));
    for (i = 0; i < w * h; i++) {
        g->cells[i].text = xstrdup(" ");
        g->cells[i].style = style_default();
        g->cells[i].cont = false;
    }
    return g;
}

static void grid_free(Grid *g) {
    int i;
    for (i = 0; i < g->w * g->h; i++) {
        free(g->cells[i].text);
    }
    free(g->cells);
    free(g);
}

static bool grid_index(const Grid *g, int x, int y, size_t *out) {
    if (x < 0 || y < 0 || x >= g->w || y >= g->h) {
        return false;
    }
    *out = (size_t)y * (size_t)g->w + (size_t)x;
    return true;
}

static void grid_fill(Grid *g, Rect rect, Style style) {
    int y;
    for (y = rect.y; y < rect.y + rect.h; y++) {
        int x;
        for (x = rect.x; x < rect.x + rect.w; x++) {
            size_t idx;
            if (grid_index(g, x, y, &idx)) {
                free(g->cells[idx].text);
                g->cells[idx].text = xstrdup(" ");
                g->cells[idx].style = style;
                g->cells[idx].cont = false;
            }
        }
    }
}

typedef struct {
    StrBuf text;
    int width;
} Cluster;

static Cluster *make_clusters(const char *text, size_t *out_count) {
    size_t count = 0;
    size_t cap = 0;
    Cluster *items = NULL;
    size_t len = strlen(text);
    size_t i = 0;

    while (i < len) {
        uint32_t cp;
        size_t used = utf8_decode_one(text + i, len - i, &cp);
        char bytes[4];
        size_t n = utf8_encode(cp, bytes);
        if (utf8_is_combining(cp) && count > 0) {
            sb_putn(&items[count - 1].text, bytes, n);
        } else {
            if (count == cap) {
                size_t new_cap = cap ? cap * 2 : 8;
                items = xrealloc(items, new_cap * sizeof(Cluster));
                cap = new_cap;
            }
            sb_init(&items[count].text);
            sb_putn(&items[count].text, bytes, n);
            items[count].width = utf8_cluster_width(cp);
            count++;
        }
        i += used;
    }
    *out_count = count;
    return items;
}

static void free_clusters(Cluster *items, size_t count) {
    size_t i;
    for (i = 0; i < count; i++) {
        sb_free(&items[i].text);
    }
    free(items);
}

static int display_width(const char *text) {
    size_t count;
    Cluster *items = make_clusters(text, &count);
    int width = 0;
    size_t i;
    for (i = 0; i < count; i++) {
        width += items[i].width;
    }
    free_clusters(items, count);
    return width;
}

static char *truncate_text(const char *text, int max_width) {
    StrBuf out;
    size_t count;
    Cluster *items = make_clusters(text, &count);
    int used = 0;
    size_t i;

    sb_init(&out);
    for (i = 0; i < count; i++) {
        if (used + items[i].width > max_width) {
            break;
        }
        sb_putn(&out, items[i].text.data, items[i].text.len);
        used += items[i].width;
    }
    free_clusters(items, count);
    return sb_detach(&out);
}

static void cell_append(Cell *cell, const char *data, size_t len) {
    size_t old = strlen(cell->text);
    cell->text = xrealloc(cell->text, old + len + 1);
    memcpy(cell->text + old, data, len);
    cell->text[old + len] = '\0';
}

static void grid_put(Grid *g, int x, int y, const char *text, Style style,
                     int limit_x) {
    size_t count;
    Cluster *items = make_clusters(text, &count);
    int cx = x;
    int boundary = g->w < limit_x ? g->w : limit_x;
    size_t i;

    for (i = 0; i < count; i++) {
        int width = items[i].width;
        size_t idx;
        if (width == 0) {
            if (cx > x) {
                if (grid_index(g, cx - 1, y, &idx)) {
                    cell_append(&g->cells[idx], items[i].text.data,
                                items[i].text.len);
                }
            }
            continue;
        }
        if (cx >= boundary) {
            break;
        }
        if (grid_index(g, cx, y, &idx)) {
            free(g->cells[idx].text);
            g->cells[idx].text =
                xstrndup(items[i].text.data, items[i].text.len);
            g->cells[idx].style = style;
            g->cells[idx].cont = false;
        }
        if (width == 2) {
            size_t next;
            if (grid_index(g, cx + 1, y, &next)) {
                free(g->cells[next].text);
                g->cells[next].text = xstrdup(" ");
                g->cells[next].style = style;
                g->cells[next].cont = true;
            }
        }
        cx += width;
    }
    free_clusters(items, count);
}

static void trim_ascii_end(char *s) {
    size_t len = strlen(s);
    while (len > 0 &&
           (s[len - 1] == ' ' || s[len - 1] == '\t' ||
            s[len - 1] == '\n' || s[len - 1] == '\r' ||
            s[len - 1] == '\f' || s[len - 1] == '\v')) {
        s[--len] = '\0';
    }
}

static char *grid_to_plain(const Grid *g) {
    StrBuf out;
    StrBuf row;
    int y;

    sb_init(&out);
    sb_init(&row);
    for (y = 0; y < g->h; y++) {
        int x;
        row.len = 0;
        if (row.data) {
            row.data[0] = '\0';
        }
        for (x = 0; x < g->w; x++) {
            size_t idx;
            if (grid_index(g, x, y, &idx) && !g->cells[idx].cont) {
                sb_puts(&row, g->cells[idx].text);
            }
        }
        trim_ascii_end(row.data ? row.data : "");
        if (row.data) {
            sb_puts(&out, row.data);
        }
        if (y + 1 < g->h) {
            sb_putc(&out, '\n');
        }
    }
    sb_free(&row);
    return sb_detach(&out);
}

static char *grid_to_ansi(const Grid *g) {
    StrBuf out;
    StrBuf row;
    int y;
    Style initial = style_default();

    sb_init(&out);
    sb_init(&row);
    for (y = 0; y < g->h; y++) {
        int x;
        Style current = initial;
        bool open = false;
        row.len = 0;
        if (row.data) {
            row.data[0] = '\0';
        }
        for (x = 0; x < g->w; x++) {
            size_t idx;
            Cell *cell;
            if (!grid_index(g, x, y, &idx)) {
                continue;
            }
            cell = &g->cells[idx];
            if (cell->cont) {
                continue;
            }
            if (!style_equal(cell->style, current)) {
                sb_puts(&row, "\x1b[0m");
                if (cell->style.bold) {
                    sb_puts(&row, "\x1b[1m");
                }
                if (cell->style.reverse) {
                    sb_puts(&row, "\x1b[7m");
                }
                if (cell->style.fg >= 0) {
                    sb_printf(&row, "\x1b[38;5;%dm", cell->style.fg);
                }
                if (cell->style.bg >= 0) {
                    sb_printf(&row, "\x1b[48;5;%dm", cell->style.bg);
                }
                current = cell->style;
                open = true;
            }
            sb_puts(&row, cell->text);
        }
        if (open) {
            sb_puts(&row, "\x1b[0m");
        }
        trim_ascii_end(row.data ? row.data : "");
        if (row.data) {
            sb_puts(&out, row.data);
        }
        if (y + 1 < g->h) {
            sb_putc(&out, '\n');
        }
    }
    sb_free(&row);
    return sb_detach(&out);
}

static char *fill_bar(int width) {
    StrBuf out;
    int i;
    sb_init(&out);
    for (i = 0; i < width; i++) {
        sb_puts(&out, "█");
    }
    return sb_detach(&out);
}

/* ------------------------------------------------------------------------- */
/* Application state                                                          */
/* ------------------------------------------------------------------------- */

typedef struct {
    Tree tree;
    char *source;
    char *output;
    bool error;
    char *status;
    char *view;
    bool help;
    NamedStreamSummary *streams;
    size_t stream_count;
    Stream current;
    bool has_current;
} App;

typedef struct {
    const char *ptr;
    size_t len;
} TextLine;

static TextLine *split_text_lines(const char *text, size_t *out_count) {
    size_t count = 0;
    size_t cap = 0;
    TextLine *lines = NULL;
    const char *p = text;

    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (len > 0 && p[len - 1] == '\r') {
            len--;
        }
        if (count == cap) {
            size_t new_cap = cap ? cap * 2 : 16;
            lines = xrealloc(lines, new_cap * sizeof(TextLine));
            cap = new_cap;
        }
        lines[count].ptr = p;
        lines[count].len = len;
        count++;
        if (!nl) {
            break;
        }
        p = nl + 1;
    }
    *out_count = count;
    return lines;
}

static size_t text_line_count(const char *text) {
    size_t count;
    TextLine *lines = split_text_lines(text, &count);
    free(lines);
    return count;
}

static bool text_is_blank(const char *text) {
    const unsigned char *p = (const unsigned char *)text;
    while (*p) {
        if (!isspace(*p)) {
            return false;
        }
        p++;
    }
    return true;
}

static void set_string(char **dst, const char *value) {
    free(*dst);
    *dst = xstrdup(value ? value : "");
}

static void set_statusf(App *app, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

static void set_statusf(App *app, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    set_string(&app->status, buf);
}

static void app_clear_flow(App *app) {
    size_t i;
    for (i = 0; i < app->stream_count; i++) {
        free(app->streams[i].name);
    }
    free(app->streams);
    app->streams = NULL;
    app->stream_count = 0;
    if (app->has_current) {
        stream_free(&app->current);
        app->has_current = false;
    }
    memset(&app->current, 0, sizeof(app->current));
}

static void app_free(App *app) {
    app_clear_flow(app);
    free(app->source);
    free(app->output);
    free(app->status);
    free(app->view);
    arena_free(&app->tree.arena);
    memset(app, 0, sizeof(*app));
}

static void app_run(App *app) {
    Outcome outcome;
    RillError err;

    memset(&outcome, 0, sizeof(outcome));
    memset(&err, 0, sizeof(err));
    if (!rill_execute(app->source, &outcome, &err)) {
        char buf[1200];
        free(app->output);
        snprintf(buf, sizeof(buf), "Rill error [line %d]: %s", err.line,
                 err.msg);
        app->output = xstrdup(buf);
        app_clear_flow(app);
        app->error = true;
        set_string(&app->status, "ข้อผิดพลาด · ตรวจสอบบรรทัด");
        return;
    }
    free(app->output);
    app->output = outcome.output;
    outcome.output = NULL;
    app_clear_flow(app);
    app->streams = outcome.streams;
    app->stream_count = outcome.stream_count;
    outcome.streams = NULL;
    outcome.stream_count = 0;
    if (outcome.has_current) {
        app->current = outcome.current;
        app->has_current = true;
        outcome.has_current = false;
        memset(&outcome.current, 0, sizeof(outcome.current));
    }
    outcome_free(&outcome);
    app->error = false;
    if (app->output[0] == '\0') {
        set_string(&app->status, "เรียกใช้แล้ว · ไม่มีผลลัพธ์");
    } else {
        set_string(&app->status, "เรียกใช้แล้ว · สำเร็จ");
    }
}

static void app_load_example(App *app, size_t n) {
    if (n < 1 || n > sizeof(EXAMPLES) / sizeof(EXAMPLES[0])) {
        app->error = true;
        set_statusf(app, "ใช้: ตัวอย่าง 1–%zu",
                    sizeof(EXAMPLES) / sizeof(EXAMPLES[0]));
        return;
    }
    set_string(&app->source, EXAMPLES[n - 1][1]);
    app->error = false;
    app_run(app);
    set_statusf(app, "ตัวอย่าง %zu · %s", n, EXAMPLES[n - 1][0]);
}

static void app_init(App *app) {
    memset(app, 0, sizeof(*app));
    build_ui(&app->tree);
    app->source = xstrdup("");
    app->output = xstrdup("");
    app->status = xstrdup("พร้อม");
    app->view = xstrdup("การไหล");
    app->help = false;
    app->error = false;
    app_load_example(app, 1);
}

static void app_set_source(App *app, char *source) {
    free(app->source);
    app->source = source;
    app->error = false;
    set_statusf(app, "แก้ไขแล้ว · %zu บรรทัด", text_line_count(app->source));
}

static void app_clear(App *app) {
    set_string(&app->source, "");
    set_string(&app->output, "");
    app_clear_flow(app);
    app->error = false;
    set_string(&app->status, "ล้างแล้ว");
}

static char *app_bind(const App *app, const char *key) {
    StrBuf out;
    sb_init(&out);
    if (strcmp(key, "สถานะ") == 0) {
        sb_puts(&out, app->status);
    } else if (strcmp(key, "สถานะไหล") == 0) {
        if (!app->has_current) {
            sb_puts(&out, "ว่าง");
        } else if (app->current.kind == STREAM_SCALAR) {
            char *value = value_render(&app->current.scalar, true);
            sb_printf(&out, "สเกลาร์ %s", value);
            free(value);
        } else if (value_array_all_windows(&app->current.seq)) {
            sb_printf(&out, "หน้าต่าง %zu แถบ", app->current.seq.len);
        } else {
            sb_printf(&out, "สตรีม %zu ค่า", app->current.seq.len);
        }
    } else if (strcmp(key, "จำนวนสตรีม") == 0) {
        size_t total = 0;
        size_t i;
        for (i = 0; i < app->stream_count; i++) {
            total += app->streams[i].len;
        }
        sb_printf(&out, "%zu", total);
    } else if (strcmp(key, "จำนวนผลลัพธ์") == 0) {
        size_t count = text_line_count(app->output);
        if (count < 1) {
            count = 1;
        }
        sb_printf(&out, "%zu", count);
    } else if (strcmp(key, "โหมด") == 0) {
        sb_puts(&out, app->view);
    } else if (strcmp(key, "ตำแหน่ง") == 0) {
        sb_puts(&out, "rill://stream");
    } else if (strcmp(key, "เวอร์ชัน") == 0) {
        sb_puts(&out, "ริล 1.0 · TUI");
    }
    return sb_detach(&out);
}

/* ------------------------------------------------------------------------- */
/* Node drawing                                                               */
/* ------------------------------------------------------------------------- */

static int style_color(const char *name, int fallback) {
    int index = palette_index(name);
    return index >= 0 ? index : fallback;
}

static void draw_box(Grid *grid, Rect rect, int border, int bg,
                     const char *title, int title_color) {
    Style style;
    int x2;
    int y2;
    int x;
    int y;

    if (rect.w < 2 || rect.h < 2) {
        return;
    }
    style = style_make(border, bg, false, false);
    x2 = rect.x + rect.w - 1;
    y2 = rect.y + rect.h - 1;
    grid_put(grid, rect.x, rect.y, "┌", style, x2);
    grid_put(grid, x2, rect.y, "┐", style, x2 + 1);
    grid_put(grid, rect.x, y2, "└", style, x2);
    grid_put(grid, x2, y2, "┘", style, x2 + 1);
    for (x = rect.x + 1; x < x2; x++) {
        grid_put(grid, x, rect.y, "─", style, x2);
        grid_put(grid, x, y2, "─", style, x2);
    }
    for (y = rect.y + 1; y < y2; y++) {
        grid_put(grid, rect.x, y, "│", style, x2);
        grid_put(grid, x2, y, "│", style, x2 + 1);
    }
    if (title[0] != '\0' && rect.w > 6) {
        StrBuf label;
        char *clipped;
        int limit = rect.w - 2;
        sb_init(&label);
        sb_printf(&label, " %s ", title);
        if (display_width(label.data ? label.data : "") > limit) {
            clipped = truncate_text(label.data ? label.data : "", limit);
        } else {
            clipped = sb_detach(&label);
        }
        sb_free(&label);
        grid_put(grid, rect.x + 2, rect.y, clipped,
                 style_make(title_color >= 0 ? title_color : border, bg, true,
                            false),
                 x2);
        free(clipped);
    }
}

static bool cond_ok(const Node *node, const App *app) {
    if (node->cond.kind == COND_VIEW) {
        return app->view && strcmp(app->view, node->cond.view) == 0;
    }
    if (node->cond.kind == COND_HELP) {
        return app->help;
    }
    return true;
}

static const char *component_text(const Node *node) {
    if (node->title[0] != '\0') {
        return node->title;
    }
    return node->action ? node->action : "";
}

static void draw_editor(Grid *grid, Rect rect, const App *app, Style inherited) {
    int code_color = palette_index("ข้อความ");
    int dim = palette_index("มืด");
    int accent = palette_index("เน้น");
    Style base;
    TextLine *lines;
    size_t line_count;
    int area;
    bool show_footer;
    int visible;
    int i;

    base = style_make(code_color >= 0 ? code_color : inherited.fg, inherited.bg,
                      false, false);
    if (text_is_blank(app->source)) {
        grid_put(grid, rect.x, rect.y,
                 "# ว่าง — พิมพ์ แก้ไข เพื่อเขียนโค้ด แล้วปิดด้วย :จบ",
                 style_make(dim, inherited.bg, false, false), rect.x + rect.w);
        return;
    }
    lines = split_text_lines(app->source, &line_count);
    area = rect.h > 0 ? rect.h : 0;
    show_footer = line_count > (size_t)area;
    visible = show_footer ? (area - 1 > 0 ? area - 1 : 0) : area;
    for (i = 0; i < visible && (size_t)i < line_count; i++) {
        int row = rect.y + i;
        char number[64];
        char *content;
        snprintf(number, sizeof(number), "%3zu", (size_t)i + 1);
        grid_put(grid, rect.x, row, number,
                 style_make(dim, inherited.bg, false, false), rect.x + rect.w);
        grid_put(grid, rect.x + 4, row, "│",
                 style_make(dim, inherited.bg, false, false), rect.x + rect.w);
        content = xstrndup(lines[i].ptr, lines[i].len);
        grid_put(grid, rect.x + 6, row, content, base, rect.x + rect.w);
        free(content);
    }
    if (show_footer) {
        size_t hidden = line_count - (size_t)visible;
        StrBuf footer;
        sb_init(&footer);
        sb_printf(&footer, "… +%zu บรรทัด", hidden);
        grid_put(grid, rect.x, rect.y + visible, footer.data,
                 style_make(accent, inherited.bg, false, false), rect.x + rect.w);
        sb_free(&footer);
    }
    free(lines);
}

static void draw_output(Grid *grid, Rect rect, const App *app, Style inherited) {
    int normal = style_color("ข้อความ", inherited.fg);
    int warn = palette_index("เตือน");
    int dim = palette_index("มืด");
    int fg = app->error && warn >= 0 ? warn : normal;
    Style style = style_make(fg, inherited.bg, false, false);
    TextLine *lines;
    size_t line_count;
    int area;
    bool show_footer;
    int visible;
    int i;

    if (app->output[0] == '\0') {
        grid_put(grid, rect.x, rect.y,
                 "— ยังไม่มีผลลัพธ์ · พิมพ์ เรียกใช้ —",
                 style_make(dim, inherited.bg, false, false), rect.x + rect.w);
        return;
    }
    lines = split_text_lines(app->output, &line_count);
    area = rect.h > 0 ? rect.h : 0;
    show_footer = line_count > (size_t)area;
    visible = show_footer ? (area - 1 > 0 ? area - 1 : 0) : area;
    for (i = 0; i < visible && (size_t)i < line_count; i++) {
        char *line = xstrndup(lines[i].ptr, lines[i].len);
        grid_put(grid, rect.x, rect.y + i, line, style, rect.x + rect.w);
        free(line);
    }
    if (show_footer) {
        StrBuf footer;
        size_t hidden = line_count - (size_t)visible;
        sb_init(&footer);
        sb_printf(&footer, "… +%zu บรรทัด", hidden);
        grid_put(grid, rect.x, rect.y + visible, footer.data,
                 style_make(dim, inherited.bg, false, false), rect.x + rect.w);
        sb_free(&footer);
    }
    free(lines);
}

static void draw_streams(Grid *grid, Rect rect, const App *app,
                         Style inherited) {
    int dim = palette_index("มืด");
    int accent = palette_index("เน้น");
    int rows = rect.h > 0 ? rect.h : 0;
    size_t i;

    if (app->stream_count == 0) {
        grid_put(grid, rect.x, rect.y, "— ยังไม่มีสตรีม —",
                 style_make(dim, inherited.bg, false, false), rect.x + rect.w);
        return;
    }
    for (i = 0; i < app->stream_count && (int)i < rows; i++) {
        int row = rect.y + (int)i;
        char *label = truncate_text(app->streams[i].name, rect.w - 8);
        char count[64];
        char *text;
        int count_width;

        grid_put(grid, rect.x, row, "•",
                 style_make(accent, inherited.bg, false, false),
                 rect.x + rect.w);
        grid_put(grid, rect.x + 2, row, label,
                 style_make(style_color("ข้อความ", inherited.fg), inherited.bg,
                            false, false),
                 rect.x + rect.w);
        free(label);
        snprintf(count, sizeof(count), "%zu", app->streams[i].len);
        count_width = display_width(count);
        text = xstrdup(count);
        grid_put(grid, rect.x + rect.w - count_width - 1, row, text,
                 style_make(style_color("มรกต", accent), inherited.bg, false,
                            false),
                 rect.x + rect.w);
        free(text);
    }
}

static void draw_timeline(Grid *grid, Rect rect, const App *app,
                          Style inherited) {
    int dim = palette_index("มืด");
    int accent = palette_index("เน้น");
    int gold = palette_index("ทอง");
    int bg = inherited.bg;
    int rows;
    size_t i;

    if (!app->has_current) {
        const char *msg = app->error ? "เส้นเวลาว่าง · โค้ดมีข้อผิดพลาด"
                                     : "เส้นเวลาว่าง · พิมพ์ เรียกใช้";
        grid_put(grid, rect.x, rect.y, msg,
                 style_make(dim, bg, false, false), rect.x + rect.w);
        return;
    }
    if (app->current.kind == STREAM_SCALAR) {
        char *value = value_render(&app->current.scalar, true);
        grid_put(grid, rect.x, rect.y, "สเกลาร์",
                 style_make(dim, bg, false, false), rect.x + rect.w);
        grid_put(grid, rect.x, rect.y + 1, value,
                 style_make(accent, bg, true, false), rect.x + rect.w);
        free(value);
        return;
    }
    if (app->current.seq.len == 0) {
        grid_put(grid, rect.x, rect.y, "สตรีมว่าง",
                 style_make(dim, bg, false, false), rect.x + rect.w);
        return;
    }
    rows = rect.h - 2 > 0 ? rect.h - 2 : 0;
    if (value_array_all_windows(&app->current.seq)) {
        StrBuf header;
        sb_init(&header);
        sb_printf(&header, "หน้าต่าง %zu แถบ", app->current.seq.len);
        grid_put(grid, rect.x, rect.y, header.data,
                 style_make(gold, bg, true, false), rect.x + rect.w);
        sb_free(&header);
        for (i = 0; i < app->current.seq.len && (int)i < rows; i++) {
            const Value *value = &app->current.seq.items[i];
            StrBuf joined;
            size_t j;
            char *text;
            sb_init(&joined);
            sb_puts(&joined, "▕ ");
            if (value->kind == VALUE_LIST) {
                for (j = 0; j < value->as.list.len; j++) {
                    char *item = value_render(&value->as.list.items[j], true);
                    if (j > 0) {
                        sb_putc(&joined, ' ');
                    }
                    sb_puts(&joined, item);
                    free(item);
                }
            }
            text = truncate_text(joined.data ? joined.data : "", rect.w - 4);
            grid_put(grid, rect.x, rect.y + 1 + (int)i, text,
                     style_make(accent, bg, false, false), rect.x + rect.w);
            free(text);
            sb_free(&joined);
        }
        return;
    }
    {
        bool all_numbers = true;
        double maxabs = 0.0;
        StrBuf header;
        sb_init(&header);
        sb_printf(&header, "สตรีม %zu ค่า", app->current.seq.len);
        grid_put(grid, rect.x, rect.y, header.data,
                 style_make(gold, bg, true, false), rect.x + rect.w);
        sb_free(&header);
        for (i = 0; i < app->current.seq.len; i++) {
            if (app->current.seq.items[i].kind != VALUE_NUM) {
                all_numbers = false;
                break;
            }
            maxabs = fmax(maxabs, fabs(app->current.seq.items[i].as.num));
        }
        if (all_numbers) {
            if (maxabs < 1.0) {
                maxabs = 1.0;
            }
            for (i = 0; i < app->current.seq.len && (int)i < rows; i++) {
                double n = app->current.seq.items[i].as.num;
                int row = rect.y + 1 + (int)i;
                char label[64];
                char number[512];
                char *value;
                int value_width;
                int bar_max;
                int bar_len;
                char *bar;
                snprintf(label, sizeof(label), "%2zu", i + 1);
                grid_put(grid, rect.x, row, label,
                         style_make(dim, bg, false, false), rect.x + rect.w);
                fmt_num(number, sizeof(number), n);
                value = truncate_text(number, (rect.w - 6) > 1 ? rect.w - 6 : 1);
                value_width = display_width(value);
                bar_max = rect.w - 5 - value_width;
                if (bar_max < 1) {
                    bar_max = 1;
                }
                bar_len = (int)round((fabs(n) / maxabs) * (double)bar_max);
                bar = fill_bar(bar_len);
                grid_put(grid, rect.x + 3, row, bar,
                         style_make(accent, bg, false, false),
                         rect.x + 3 + bar_max);
                free(bar);
                grid_put(grid, rect.x + rect.w - value_width - 1, row, value,
                         style_make(style_color("ข้อความ", inherited.fg), bg,
                                    false, false),
                         rect.x + rect.w);
                free(value);
            }
        } else {
            for (i = 0; i < app->current.seq.len && (int)i < rows; i++) {
                char *value = value_render(&app->current.seq.items[i], true);
                grid_put(grid, rect.x, rect.y + 1 + (int)i, value,
                         style_make(accent, bg, false, false),
                         rect.x + rect.w);
                free(value);
            }
        }
    }
}

static void draw_prompt(Grid *grid, Rect rect, Style inherited) {
    int accent = palette_index("เน้น");
    grid_put(grid, rect.x, rect.y, "ริล❯ ",
             style_make(accent, inherited.bg, true, false), rect.x + rect.w);
}

static void draw_node(const App *app, const Node *node, Rect parent,
                      Style inherited, Grid *grid) {
    int ox;
    int oy;
    int w;
    int h;
    Rect rect;

    if (!cond_ok(node, app)) {
        return;
    }
    if (strcmp(node->kind, "เมื่อ") == 0) {
        size_t i;
        for (i = 0; i < node->child_count; i++) {
            draw_node(app, node->children[i], parent, inherited, grid);
        }
        return;
    }
    if (rect_is_empty(parent)) {
        return;
    }
    ox = parent.x + resolve_dim(node->x, parent.w);
    oy = parent.y + resolve_dim(node->y, parent.h);
    w = node->has_w ? resolve_dim(node->w, parent.w)
                    : parent.w - (ox - parent.x);
    h = node->has_h ? resolve_dim(node->h, parent.h)
                    : parent.h - (oy - parent.y);
    rect.x = ox;
    rect.y = oy;
    rect.w = w;
    rect.h = h;
    if (rect_is_empty(rect) || rect.x >= grid->w || rect.y >= grid->h) {
        return;
    }

    if (strcmp(node->kind, "หน้าต่าง") == 0) {
        int bg = style_color(node->fill, inherited.bg);
        int fg = style_color(node->fg, inherited.fg);
        Style panel = style_make(fg, bg, node->bold, node->inverse);
        Rect content;
        size_t i;
        grid_fill(grid, rect, panel);
        content = rect;
        if (node->border) {
            int border = palette_index(node->border);
            draw_box(grid, rect, border, bg, node->title, fg);
            content = rect_inset(rect, 1);
        }
        for (i = 0; i < node->child_count; i++) {
            draw_node(app, node->children[i], content, panel, grid);
        }
        return;
    }
    if (strcmp(node->kind, "เส้น") == 0) {
        int fg = style_color(node->fill, inherited.fg);
        Style style = style_make(fg, inherited.bg, node->bold, node->inverse);
        StrBuf line;
        int x;
        sb_init(&line);
        for (x = 0; x < (rect.w > 0 ? rect.w : 0); x++) {
            sb_puts(&line, "─");
        }
        grid_put(grid, rect.x, rect.y, line.data ? line.data : "", style,
                 rect.x + rect.w);
        sb_free(&line);
        return;
    }
    if (strcmp(node->kind, "ตัวแก้ไข") == 0) {
        draw_editor(grid, rect, app, inherited);
        return;
    }
    if (strcmp(node->kind, "ผลลัพธ์") == 0) {
        draw_output(grid, rect, app, inherited);
        return;
    }
    if (strcmp(node->kind, "รายการสตรีม") == 0) {
        draw_streams(grid, rect, app, inherited);
        return;
    }
    if (strcmp(node->kind, "เส้นเวลา") == 0) {
        draw_timeline(grid, rect, app, inherited);
        return;
    }
    if (strcmp(node->kind, "รับคำสั่ง") == 0) {
        draw_prompt(grid, rect, inherited);
        return;
    }
    if (strcmp(node->kind, "ไฟ") == 0) {
        int fg = app->error ? palette_index("เตือน")
                            : style_color(node->fg, inherited.fg);
        grid_put(grid, rect.x, rect.y, "●",
                 style_make(fg, inherited.bg, true, false), rect.x + rect.w);
        return;
    }
    if (strcmp(node->kind, "ปุ่ม") == 0) {
        StrBuf text;
        sb_init(&text);
        sb_printf(&text, "[ %s ]", component_text(node));
        grid_put(grid, rect.x, rect.y, text.data,
                 style_make(style_color(node->fg, inherited.fg), inherited.bg,
                            true, node->inverse),
                 rect.x + rect.w);
        sb_free(&text);
        return;
    }
    if (strcmp(node->kind, "แท็บ") == 0) {
        bool active = node->view && app->view &&
                      strcmp(node->view, app->view) == 0;
        StrBuf text;
        int fallback = active ? palette_index("เน้น") : 245;
        sb_init(&text);
        sb_printf(&text, "%s%s", active ? "▸ " : "  ", component_text(node));
        grid_put(grid, rect.x, rect.y, text.data,
                 style_make(style_color(node->fg, fallback), inherited.bg,
                            active, active),
                 rect.x + rect.w);
        sb_free(&text);
        return;
    }
    if (strcmp(node->kind, "ชิป") == 0) {
        StrBuf text;
        sb_init(&text);
        sb_printf(&text, "[ %s ]", component_text(node));
        grid_put(grid, rect.x, rect.y, text.data,
                 style_make(style_color(node->fg, inherited.fg), inherited.bg,
                            false, false),
                 rect.x + rect.w);
        sb_free(&text);
        return;
    }
    {
        char *bound = NULL;
        const char *text = node->title;
        int fg;
        Style style;
        int text_width;
        int tx = rect.x;
        if (node->bind) {
            bound = app_bind(app, node->bind);
            if (bound[0] != '\0') {
                text = bound;
            }
        }
        if (node->bind && strcmp(node->bind, "สถานะ") == 0 && app->error) {
            fg = palette_index("เตือน");
        } else {
            fg = style_color(node->fg, inherited.fg);
        }
        style = style_make(fg, style_color(node->fill, inherited.bg),
                           node->bold, node->inverse);
        text_width = display_width(text);
        if (node->align == ALIGN_CENTER) {
            tx = rect.x + (rect.w - text_width) / 2;
        } else if (node->align == ALIGN_RIGHT) {
            tx = rect.x + rect.w - text_width;
        }
        grid_put(grid, tx, rect.y, text, style, rect.x + rect.w);
        free(bound);
    }
}

static char *app_render(const App *app, int width, int height, bool color) {
    Grid *grid = grid_new(width, height);
    Rect parent;
    Style base = style_make(palette_index("ข้อความ"), -1, false, false);
    size_t i;
    char *out;

    parent.x = 0;
    parent.y = 0;
    parent.w = width;
    parent.h = height;
    for (i = 0; i < app->tree.root->child_count; i++) {
        draw_node(app, app->tree.root->children[i], parent, base, grid);
    }
    out = color ? grid_to_ansi(grid) : grid_to_plain(grid);
    grid_free(grid);
    return out;
}

/* ------------------------------------------------------------------------- */
/* Interactive loop                                                           */
/* ------------------------------------------------------------------------- */

typedef enum {
    CMD_RUN,
    CMD_EXAMPLE,
    CMD_CLEAR,
    CMD_HELP,
    CMD_EDIT,
    CMD_VIEW,
    CMD_QUIT,
    CMD_EMPTY,
    CMD_UNKNOWN
} CommandKind;

typedef struct {
    CommandKind kind;
    size_t example;
    bool has_example;
    char view[32];
    char message[512];
} Command;

static bool parse_decimal_unsigned(const char *s, size_t *out) {
    unsigned long long value = 0;
    const char *p = s;
    if (!s || !*s) {
        return false;
    }
    if (*p == '+') {
        p++;
    }
    if (!*p) {
        return false;
    }
    for (; *p; p++) {
        unsigned digit;
        if (*p < '0' || *p > '9') {
            return false;
        }
        digit = (unsigned)(*p - '0');
        if (value > (SIZE_MAX - digit) / 10) {
            return false;
        }
        value = value * 10 + digit;
    }
    *out = (size_t)value;
    return true;
}

static void parse_command(char *line, Command *cmd) {
    char *save = NULL;
    char *head;
    memset(cmd, 0, sizeof(*cmd));
    head = strtok_r(line, " \t\r\n\v\f", &save);
    if (!head) {
        cmd->kind = CMD_EMPTY;
        return;
    }
    if (strcmp(head, "เรียกใช้") == 0) {
        cmd->kind = CMD_RUN;
    } else if (strcmp(head, "ตัวอย่าง") == 0) {
        char *arg = strtok_r(NULL, " \t\r\n\v\f", &save);
        size_t n;
        cmd->kind = CMD_EXAMPLE;
        if (arg && parse_decimal_unsigned(arg, &n)) {
            cmd->example = n;
            cmd->has_example = true;
        }
    } else if (strcmp(head, "ล้าง") == 0) {
        cmd->kind = CMD_CLEAR;
    } else if (strcmp(head, "ช่วยเหลือ") == 0) {
        cmd->kind = CMD_HELP;
    } else if (strcmp(head, "แก้ไข") == 0) {
        cmd->kind = CMD_EDIT;
    } else if (strcmp(head, "มุมมอง") == 0) {
        char *arg = strtok_r(NULL, " \t\r\n\v\f", &save);
        if (arg && (strcmp(arg, "การไหล") == 0 ||
                    strcmp(arg, "ร่องรอย") == 0)) {
            cmd->kind = CMD_VIEW;
            snprintf(cmd->view, sizeof(cmd->view), "%s", arg);
        } else {
            cmd->kind = CMD_UNKNOWN;
            snprintf(cmd->message, sizeof(cmd->message),
                     "มุมมอง ต้องเป็น การไหล หรือ ร่องรอย");
        }
    } else if (strcmp(head, "ออก") == 0 || strcmp(head, "ออกจาก") == 0) {
        cmd->kind = CMD_QUIT;
    } else {
        cmd->kind = CMD_UNKNOWN;
        snprintf(cmd->message, sizeof(cmd->message),
                 "ไม่รู้จักคำสั่ง `%s`", head);
    }
}

static bool line_is_end_marker(const char *line) {
    const unsigned char *p = (const unsigned char *)line;
    size_t len;
    while (*p && isspace(*p)) {
        p++;
    }
    len = strlen((const char *)p);
    while (len > 0 && isspace(p[len - 1])) {
        len--;
    }
    return len == strlen(":จบ") && memcmp(p, ":จบ", len) == 0;
}

static char *edit_source(bool tty) {
    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    StrBuf collected;

    putchar('\n');
    puts("แก้ไข · พิมพ์โค้ดหลายบรรทัด ปิดด้วย :จบ");
    sb_init(&collected);
    for (;;) {
        if (tty) {
            fputs("... ", stdout);
            fflush(stdout);
        }
        n = getline(&line, &cap, stdin);
        if (n < 0) {
            break;
        }
        if (line_is_end_marker(line)) {
            break;
        }
        sb_putn(&collected, line, (size_t)n);
        if (n == 0 || line[n - 1] != '\n') {
            sb_putc(&collected, '\n');
        }
    }
    free(line);
    return sb_detach(&collected);
}

static bool terminal_size(int *out_w, int *out_h) {
    if (isatty(STDOUT_FILENO)) {
        struct winsize ws;
        if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 &&
            ws.ws_row > 0) {
            *out_w = ws.ws_col;
            *out_h = ws.ws_row;
            return true;
        }
    }
    {
        const char *cols = getenv("COLUMNS");
        const char *lines = getenv("LINES");
        size_t w;
        size_t h;
        if (cols && lines && parse_decimal_unsigned(cols, &w) &&
            parse_decimal_unsigned(lines, &h) && w >= 40 && h >= 16 &&
            w <= INT_MAX && h <= INT_MAX) {
            *out_w = (int)w;
            *out_h = (int)h;
            return true;
        }
    }
    return false;
}

typedef struct {
    bool dump;
    bool no_color;
    bool has_width;
    bool has_height;
    int width;
    int height;
} TuiOptions;

int tui_run(int argc, char **argv) {
    TuiOptions opts;
    App app;
    int width = DESIGN_WIDTH;
    int height = DESIGN_HEIGHT;
    int i;
    bool stdout_tty;
    bool stdin_tty;
    bool color;
    bool force_color;
    char *line = NULL;
    size_t line_cap = 0;
    ssize_t n;

    memset(&opts, 0, sizeof(opts));
    for (i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--dump") == 0) {
            opts.dump = true;
        } else if (strcmp(argv[i], "--no-color") == 0) {
            opts.no_color = true;
        } else if (strcmp(argv[i], "--width") == 0) {
            size_t value;
            if (i + 1 >= argc) {
                fputs("Rill error [line 0]: `--width` ต้องมีจำนวน\n", stderr);
                return 1;
            }
            i++;
            if (!parse_decimal_unsigned(argv[i], &value) || value < 40 ||
                value > INT_MAX) {
                fputs("Rill error [line 0]: `--width` ต้องเป็นจำนวนเต็มตั้งแต่ 40\n",
                      stderr);
                return 1;
            }
            opts.has_width = true;
            opts.width = (int)value;
        } else if (strcmp(argv[i], "--height") == 0) {
            size_t value;
            if (i + 1 >= argc) {
                fputs("Rill error [line 0]: `--height` ต้องมีจำนวน\n", stderr);
                return 1;
            }
            i++;
            if (!parse_decimal_unsigned(argv[i], &value) || value < 16 ||
                value > INT_MAX) {
                fputs("Rill error [line 0]: `--height` ต้องเป็นจำนวนเต็มตั้งแต่ 16\n",
                      stderr);
                return 1;
            }
            opts.has_height = true;
            opts.height = (int)value;
        } else {
            fprintf(stderr, "Rill error [line 0]: ไม่รู้จักตัวเลือก `%s`\n",
                    argv[i]);
            return 1;
        }
    }

    app_init(&app);
    {
        int detected_w = DESIGN_WIDTH;
        int detected_h = DESIGN_HEIGHT;
        bool detected = terminal_size(&detected_w, &detected_h);
        width = opts.has_width ? opts.width
                               : (detected ? detected_w : DESIGN_WIDTH);
        height = opts.has_height ? opts.height
                                 : (detected ? detected_h : DESIGN_HEIGHT);
    }

    if (opts.dump) {
        char *frame = app_render(&app, width, height, false);
        puts(frame);
        free(frame);
        app_free(&app);
        return 0;
    }

    stdout_tty = isatty(STDOUT_FILENO) != 0;
    stdin_tty = isatty(STDIN_FILENO) != 0;
    force_color = getenv("RILL_FORCE_COLOR") != NULL &&
                  strcmp(getenv("RILL_FORCE_COLOR"), "1") == 0;
    color = !opts.no_color && (stdout_tty || force_color);

    for (;;) {
        char *frame = app_render(&app, width, height, color);
        if (stdout_tty) {
            fputs("\x1b[2J\x1b[H", stdout);
            fputs(frame, stdout);
        } else {
            puts(frame);
        }
        fflush(stdout);
        free(frame);

        n = getline(&line, &line_cap, stdin);
        if (n < 0) {
            break;
        }
        app.help = false;
        {
            char *copy = xstrdup(line);
            Command cmd;
            parse_command(copy, &cmd);
            free(copy);
            switch (cmd.kind) {
            case CMD_RUN:
                app_run(&app);
                break;
            case CMD_EXAMPLE:
                if (cmd.has_example) {
                    app_load_example(&app, cmd.example);
                } else {
                    set_statusf(&app, "ใช้: ตัวอย่าง 1–%zu",
                                sizeof(EXAMPLES) / sizeof(EXAMPLES[0]));
                }
                break;
            case CMD_CLEAR:
                app_clear(&app);
                break;
            case CMD_HELP:
                app.help = true;
                set_string(&app.status,
                           "ช่วยเหลือ · พิมพ์คำสั่งใดเพื่อปิด");
                break;
            case CMD_EDIT: {
                char *source = edit_source(stdin_tty);
                app_set_source(&app, source);
                break;
            }
            case CMD_VIEW:
                set_string(&app.view, cmd.view);
                set_statusf(&app, "มุมมอง · %s", cmd.view);
                break;
            case CMD_QUIT:
                goto done;
            case CMD_EMPTY:
                break;
            case CMD_UNKNOWN:
                app.error = true;
                set_string(&app.status, cmd.message);
                break;
            }
        }
    }

done:
    if (stdout_tty) {
        fputs("\x1b[0m\n", stdout);
        fflush(stdout);
    }
    free(line);
    app_free(&app);
    return 0;
}
