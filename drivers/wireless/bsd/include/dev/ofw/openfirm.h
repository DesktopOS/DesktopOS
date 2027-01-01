/*
 * The devicetree's properties of the one device the program has claimed, which it hands over with
 * it (struct bsd_pci in bsd.h). A node is that device's, or zero for one the devicetree does not
 * have.
 */
#ifndef _DEV_OFW_OPENFIRM_H_
#define _DEV_OFW_OPENFIRM_H_

#include <sys/types.h>

/* The node after another, which there never is: with zero, the whole tree's. */
#define OF_peer(node) ((void)(node), 0)

/* The length of a property, or -1 if the node has none of that name. */
int OF_getproplen(int node, const char *name);

/* Copies as much of a property as fits, and returns its length, or -1. */
int OF_getprop(int node, const char *name, void *into, int length);

#endif
