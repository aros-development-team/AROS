/*
    Copyright (C) 2027, The AROS Development Team. All rights reserved.

    Texts that a program gives to a listbrowser.gadget node with
    LBNCA_CopyText have to be copies, and a node can be selected by address.
*/

#include <exec/lists.h>
#include <intuition/classes.h>
#include <intuition/gadgetclass.h>
#include <gadgets/listbrowser.h>
#include <proto/alib.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/listbrowser.h>

#include <stdio.h>
#include <string.h>

#include "../../crt/test.h"

struct IntuitionBase *IntuitionBase = NULL;
struct Library *ListBrowserBase = NULL;

static struct List list;
static Object *browser;

void cleanup()
{
    if (browser) DisposeObject(browser);
    if (ListBrowserBase)
    {
        FreeListBrowserList(&list);
        CloseLibrary(ListBrowserBase);
    }
    if (IntuitionBase) CloseLibrary((struct Library *)IntuitionBase);
}

int main(void)
{
    char buffer[16];
    STRPTR text = NULL;
    IPTR value = 0;
    struct Node *nodes[3];
    struct TagItem noTags[] = { { TAG_DONE, 0 } };
    struct TagItem setTags[] =
    {
        { LBNA_Column,      0               },
        { LBNCA_CopyText,   TRUE            },
        { LBNCA_Text,       (IPTR)buffer    },
        { TAG_DONE,         0               }
    };
    struct TagItem getTags[] =
    {
        { LBNA_Column,      0               },
        { LBNCA_Text,       (IPTR)&text     },
        { TAG_DONE,         0               }
    };
    int i;

    NewList(&list);
    IntuitionBase = (struct IntuitionBase *)OpenLibrary("intuition.library", 39);
    ListBrowserBase = OpenLibrary("gadgets/listbrowser.gadget", 0);
    TEST(IntuitionBase && ListBrowserBase);

    for (i = 0; i < 3; i++)
    {
        nodes[i] = AllocListBrowserNodeA(1, noTags);
        TEST(nodes[i] != NULL);
        AddTail(&list, nodes[i]);
    }

    /* Expected: the node has its own copy, also when it is set again */
    strcpy(buffer, "first");
    SetListBrowserNodeAttrsA(nodes[0], setTags);
    strcpy(buffer, "second");
    GetListBrowserNodeAttrsA(nodes[0], getTags);
    TEST(text && !strcmp(text, "first"));
    SetListBrowserNodeAttrsA(nodes[0], setTags);
    strcpy(buffer, "third");
    GetListBrowserNodeAttrsA(nodes[0], getTags);
    TEST(text && !strcmp(text, "second"));

    browser = NewObject(NULL, "listbrowser.gadget",
        LISTBROWSER_Labels, (IPTR)&list, TAG_DONE);
    TEST(browser != NULL);

    /* Expected: the row of the node is selected */
    SetAttrs(browser, LISTBROWSER_SelectedNode, (IPTR)nodes[1], TAG_DONE);
    GetAttr(LISTBROWSER_Selected, browser, &value);
    TEST((LONG)value == 1);

    /* Expected: no scrolling before the gadget knows its height */
    SetAttrs(browser, LISTBROWSER_MakeVisible, 1, TAG_DONE);
    GetAttr(LISTBROWSER_Position, browser, &value);
    TEST((LONG)value == 0);

    cleanup();
    return OK;
}
