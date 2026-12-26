/*
 * A second layout of an unchanged tree must give the same positions.
 *
 * Containers without a layout type (cards) once measured their children with
 * the window position of the previous layout, so they grew every time anything
 * in the window caused a relayout. Headless: the drawing calls are stubs.
 */
#include "layout.h"
#include "scene_graph.h"

#include <stdio.h>

static int failures = 0;

static void expect(const char* what, float actual, float expected) {
    if (actual != expected) {
        printf("FAIL: %s is %g, expected %g\n", what, actual, expected);
        failures++;
    }
}

int main(void) {
    SGNode* root = sg_node_create(SG_NODE_CONTAINER);
    SGNode* header = sg_node_create(SG_NODE_CONTAINER);
    SGNode* card = sg_node_create(SG_NODE_CONTAINER);
    SGNode* content = sg_node_create(SG_NODE_CONTAINER);
    SGNode* footer = sg_node_create(SG_NODE_CONTAINER);
    int pass;

    root->layout_type = SG_LAYOUT_COLUMN;
    card->layout_type = SG_LAYOUT_NONE;
    for (int side = 0; side < 4; side++) card->style.padding[side] = 20.0f;
    sg_node_set_min_size(header, 0.0, 60.0);
    sg_node_set_min_size(content, 100.0, 300.0);
    content->transform.ty = 5.0f;
    sg_node_set_min_size(footer, 0.0, 30.0);

    sg_node_add_child(root, header);
    sg_node_add_child(root, card);
    sg_node_add_child(card, content);
    sg_node_add_child(root, footer);

    for (pass = 0; pass < 4; pass++) {
        sg_layout_compute(root, 960.0f, 700.0f);
        expect("header height", header->bounds.h, 60.0f);
        expect("card position", card->bounds.y, 60.0f);
        expect("card height", card->bounds.h, 345.0f);
        expect("content position", content->bounds.y, 85.0f);
        expect("footer position", footer->bounds.y, 405.0f);
        expect("footer height", footer->bounds.h, 30.0f);
    }

    sg_node_destroy(footer);
    sg_node_destroy(content);
    sg_node_destroy(card);
    sg_node_destroy(header);
    sg_node_destroy(root);
    if (failures == 0) printf("layout is stable over %d passes\n", pass);
    return failures != 0;
}
