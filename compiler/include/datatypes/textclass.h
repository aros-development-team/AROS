#ifndef	DATATYPES_TEXTCLASS_H
#define	DATATYPES_TEXTCLASS_H

/*
    Copyright © 1995-2001, The AROS Development Team. All rights reserved.
    $Id$
*/

#ifndef	UTILITY_TAGITEM_H
#   include <utility/tagitem.h>
#endif

#ifndef	DATATYPES_DATATYPESCLASS_H
#   include <datatypes/datatypesclass.h>
#endif

#ifndef	LIBRARIES_IFFPARSE_H
#   include <libraries/iffparse.h>
#endif

#define	TEXTDTCLASS		"text.datatype"

/* Attributes */

#define	TDTA_Buffer	(DTA_Dummy + 300)
#define	TDTA_BufferLen	(DTA_Dummy + 301)
#define	TDTA_LineList	(DTA_Dummy + 302)
#define	TDTA_WordSelect	(DTA_Dummy + 303)
#define	TDTA_WordDelim	(DTA_Dummy + 304)
#define	TDTA_WordWrap	(DTA_Dummy + 305)

/* There is one line structure for every line of text in the document. */

struct Line
{
    struct MinNode	ln_Link;
    STRPTR		ln_Text;
    ULONG		ln_TextLen;
    UWORD		ln_XOffset;
    UWORD		ln_YOffset;
    UWORD		ln_Width;
    UWORD		ln_Height;
    UWORD		ln_Flags;
    BYTE		ln_FgPen;
    BYTE		ln_BgPen;
    ULONG		ln_Style;
    APTR		ln_Data;
};


/* ln_Flags */

#define	LNF_LF		(1L << 0)
#define	LNF_LINK	(1L << 1)
#define	LNF_OBJECT	(1L << 2)
#define	LNF_SELECTED	(1L << 3)

/* Methods */

#define	TDTM_Dummy	(DTM_Dummy + 0x90)

/*
    Sent by text.datatype to its own object when marked text (or, with nothing
    marked, all of it) is about to be written as FTXT. A subclass that knows
    more of the text than the lines hold can give it here and returns TRUE.
    Who does not know the method returns 0, and the text of the lines is used.

    The positions are bytes in ln_Text; the last one is the first byte that is
    not marked. The lines do not change during the call, but it may come from
    another process than the one that uses the object, while si_Lock is held
    by a process that waits for this one: do not obtain si_Lock.

    Both texts must come from AllocVec() and are freed by text.datatype.
    Either may stay NULL.
*/
#define	TDTM_GETMARKED	(TDTM_Dummy + 0)

struct tdtGetMarked
{
    STACKED ULONG		MethodID;
    STACKED struct GadgetInfo	*tgm_GInfo;	/* always NULL at present */
    STACKED struct Line		*tgm_FirstLine;
    STACKED ULONG		tgm_FirstPos;
    STACKED struct Line		*tgm_LastLine;
    STACKED ULONG		tgm_LastPos;
    STACKED STRPTR		tgm_Text;	/* result: for the CHRS chunk, instead of the lines */
    STACKED ULONG		tgm_TextLen;
    STACKED STRPTR		tgm_UTF8;	/* result: for a UTF8 chunk after it */
    STACKED ULONG		tgm_UTF8Len;
};

#define	ID_FTXT		MAKE_ID('F','T','X','T')
#define	ID_CHRS		MAKE_ID('C','H','R','S')
#define	ID_UTF8		MAKE_ID('U','T','F','8')	/* the same text in UTF-8, after CHRS */

#endif /* DATATYPES_TEXTCLASS_H */
