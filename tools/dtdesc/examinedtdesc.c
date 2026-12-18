/*
    Copyright (C) 2000-2026, The AROS Development Team. All rights reserved.

    Desc: DataTypesDescriptorExaminator
*/

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <ctype.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#include <c_iff.h>

#include "dtdesc.h"

#define ID_NAME MAKE_ID('N','A','M','E')
#define ID_FVER MAKE_ID('F','V','E','R')
#define ID_DTHD MAKE_ID('D','T','H','D')
#define ID_DTYP MAKE_ID('D','T','Y','P')

struct Reader
{
 struct IFFHandle *IH;
 size_t End;
 size_t Next;
};

struct Chunk
{
 uint32_t ID;
 size_t Start;
 size_t Size;
 size_t Span;
};

/* The three chunks owned by the text description, in creator output order. */
struct TextChunks
{
 struct Chunk Name;
 struct Chunk Version;
 struct Chunk Header;
};

/****i* examinedtdesc/OpenReader *******************************************
*
*   NAME
*       OpenReader -- Open a DTYP form for exact chunk traversal.
*
*   FUNCTION
*       Uses c_iff to open the form and checks its declared length against the
*       actual file size without rounded chunk lengths. Initializes the cursor
*       immediately after the form header. Closes the handle on failure.
*
*   INPUTS
*       Reader - Destination reader state.
*       Name - Input pathname.
*
*   RESULT
*       TRUE on success; FALSE for an invalid or unreadable DTYP form.
*
****************************************************************************
*
*/
static int OpenReader(struct Reader *Reader, char *Name)
{
 uint32_t Header[3];

 Reader->IH=OpenIFF(Name);
 if(!Reader->IH)
 {
  return(FALSE);
 }

 Reader->End=FileSize(Reader->IH->TheFile);
 if(Reader->IH->IFFType!=ID_DTYP || Reader->End<sizeof(Header) ||
    fseek(Reader->IH->TheFile, 0, SEEK_SET) ||
    fread(Header, sizeof(Header), 1, Reader->IH->TheFile)!=1 ||
    Reader->End-8!=Swap32IfLE(Header[1]))
 {
  CloseIFF(Reader->IH);
  Reader->IH=NULL;
  return(FALSE);
 }

 Reader->Next=sizeof(Header);
 return(TRUE);
}

/****i* examinedtdesc/NextChunk ********************************************
*
*   NAME
*       NextChunk -- Locate the next complete top-level IFF chunk.
*
*   FUNCTION
*       Reads the unrounded chunk length and checks the header, payload and
*       optional alignment byte against the containing form. Unlike the
*       c_iff rounded read counter, Size excludes the alignment byte; Span
*       includes the original header and alignment byte. Positions the stream
*       at the payload and advances the reader's independent cursor.
*
*   INPUTS
*       Reader - Open reader whose Next cursor is within the form.
*       Chunk - Destination for the exact chunk extent.
*
*   RESULT
*       1 for a chunk, 0 at the exact end of the form, -1 on failure.
*
****************************************************************************
*
*/
static int NextChunk(struct Reader *Reader, struct Chunk *Chunk)
{
 uint32_t Header[2];
 size_t Remaining;

 if(Reader->Next==Reader->End)
 {
  return(0);
 }

 Remaining=Reader->End-Reader->Next;
 if(Remaining<sizeof(Header) ||
    fseek(Reader->IH->TheFile, (long) Reader->Next, SEEK_SET) ||
    fread(Header, sizeof(Header), 1, Reader->IH->TheFile)!=1)
 {
  return(-1);
 }

 Remaining-=sizeof(Header);
 Chunk->Size=Swap32IfLE(Header[1]);
 if(Chunk->Size>Remaining || (Chunk->Size&1)>Remaining-Chunk->Size)
 {
  return(-1);
 }

 Chunk->ID=Swap32IfLE(Header[0]);
 Chunk->Start=Reader->Next;
 Chunk->Span=sizeof(Header)+Chunk->Size+(Chunk->Size&1);
 Reader->Next+=Chunk->Span;
 return(1);
}

/****i* examinedtdesc/PrintID **********************************************
*
*   NAME
*       PrintID -- Convert a four-byte identifier to a terminated string.
*
*   FUNCTION
*       Writes the four identifier bytes in display order, followed by NUL.
*
*   INPUTS
*       ID - Identifier in host byte order.
*       Buffer - Destination for at least five bytes; NULL is ignored.
*
****************************************************************************
*
*/
static void PrintID(uint32_t ID, uint8_t *Buffer)
{
 if(!Buffer)
 {
  return;
 }

 Buffer[0]=(ID&0xFF000000)>>24;
 Buffer[1]=(ID&0xFF0000)  >>16;
 Buffer[2]=(ID&0xFF00)    >> 8;
 Buffer[3]=(ID&0xFF);
 Buffer[4]='\0';
}

/****i* examinedtdesc/StringAt *********************************************
*
*   NAME
*       StringAt -- Locate a terminated string in a DTHD payload.
*
*   INPUTS
*       Data - Complete DTHD payload.
*       Size - Exact payload size, excluding IFF padding.
*       Offset - File-relative-to-payload string offset in host byte order.
*
*   RESULT
*       Pointer into Data if a string begins after the fixed header and is
*       terminated within the payload; NULL otherwise.
*
****************************************************************************
*
*/
static const char *StringAt(const unsigned char *Data, size_t Size,
                            uint32_t Offset)
{
 if(Offset<sizeof(struct FileDataTypeHeader) || Offset>=Size ||
    !memchr(Data+Offset, '\0', Size-Offset))
 {
  return(NULL);
 }

 return((const char *) Data+Offset);
}

/****i* examinedtdesc/PrintDTHD ********************************************
*
*   NAME
*       PrintDTHD -- Print the text-owned fields of a DTHD chunk.
*
*   FUNCTION
*       Validates accessed strings and the complete recognition-mask range
*       before printing. Displays the stored signed 16-bit priority and the
*       exact mask words (FFFF is ANY). Reports flag bits that the text format
*       cannot express. Does not reinterpret recognition code or private data.
*
*   INPUTS
*       Data - Complete DTHD payload in file byte order.
*       Size - Exact payload size.
*
*   RESULT
*       TRUE after successful output; FALSE for invalid fields or output error.
*
****************************************************************************
*
*/
static int PrintDTHD(const unsigned char *Data, size_t Size)
{
 struct FileDataTypeHeader DTH;
 const char *BaseName, *Pattern;
 uint32_t MaskOffset;
 uint16_t MaskLen, Flags;
 uint8_t ID[5];
 long Priority;
 size_t i;

 if(Size<sizeof(DTH))
 {
  return(FALSE);
 }

 memcpy(&DTH, Data, sizeof(DTH));
 BaseName=StringAt(Data, Size, Swap32IfLE(DTH.dth_BaseName));
 Pattern=StringAt(Data, Size, Swap32IfLE(DTH.dth_Pattern));
 MaskOffset=Swap32IfLE(DTH.dth_Mask);
 MaskLen=Swap16IfLE(DTH.dth_MaskLen);
 Flags=Swap16IfLE(DTH.dth_Flags);
 Priority=Swap16IfLE(DTH.dth_Priority);
 if(Priority>=0x8000L)
 {
  Priority-=0x10000L;
 }

 if(!BaseName || !Pattern ||
    (MaskLen && (MaskOffset<sizeof(DTH) || MaskOffset>Size ||
                 MaskLen>(Size-MaskOffset)/2)))
 {
  return(FALSE);
 }

 fprintf(stdout, "BaseName=%s\nPattern=%s\nMask=", BaseName, Pattern);
 for(i=0; i<MaskLen; i++)
 {
  unsigned int Mask=(unsigned int) Data[MaskOffset+2*i]*256+
                    Data[MaskOffset+2*i+1];

  if(Mask==0xFFFF)
  {
   fprintf(stdout, "ANY ");
  }
  else if(Mask<=255 && isalnum((int) Mask))
  {
   fprintf(stdout, "'%c' ", (int) Mask);
  }
  else
  {
   fprintf(stdout, "0x%x ", Mask);
  }
 }
 fprintf(stdout, "\n");

 PrintID(Swap32IfLE(DTH.dth_GroupID), ID);
 fprintf(stdout, "GroupID=%s\n", ID);
 PrintID(Swap32IfLE(DTH.dth_ID), ID);
 fprintf(stdout, "ID=%s\nFlags=", ID);

 switch(Flags&0x000F)
 {
  case 0: fprintf(stdout, "DTF_BINARY"); break;
  case 1: fprintf(stdout, "DTF_ASCII"); break;
  case 2: fprintf(stdout, "DTF_IFF"); break;
  case 3: fprintf(stdout, "DTF_MISC"); break;
 }
 if(Flags&0x0010)
 {
  fprintf(stdout, ",DTF_CASE");
 }
 if(Flags&0x1000)
 {
  fprintf(stdout, ",DTF_SYSTEM1");
 }
 if(Flags&~0x1013)
 {
  fprintf(stderr, "Flags contain values not represented in a text description\n");
 }
 fprintf(stdout, "\nPriority=%ld\n", Priority);
 return(!ferror(stdout));
}

/****i* examinedtdesc/PrintStringChunk **************************************
*
*   NAME
*       PrintStringChunk -- Print a NAME or FVER payload as a text field.
*
*   FUNCTION
*       Emits bytes through the first NUL or the end of the payload. Reads
*       the entire unpadded payload in bounded blocks, even after a NUL.
*
*   INPUTS
*       Reader - Reader positioned at Chunk's payload.
*       Chunk - Exact current NAME or FVER extent.
*
*   RESULT
*       TRUE on success; FALSE on input or output error.
*
****************************************************************************
*
*/
static int PrintStringChunk(struct Reader *Reader, const struct Chunk *Chunk)
{
 unsigned char Buffer[128];
 size_t Remaining=Chunk->Size;
 int Ended=FALSE;

 fprintf(stdout, "%s=", Chunk->ID==ID_NAME ? "Name" : "Version");
 while(Remaining)
 {
  size_t Count=Remaining<sizeof(Buffer) ? Remaining : sizeof(Buffer);

  if(fread(Buffer, 1, Count, Reader->IH->TheFile)!=Count)
  {
   return(FALSE);
  }
  if(!Ended)
  {
   const unsigned char *End=memchr(Buffer, '\0', Count);
   size_t Length=End ? (size_t) (End-Buffer) : Count;

   if(fwrite(Buffer, 1, Length, stdout)!=Length)
   {
    return(FALSE);
   }
   Ended=(End!=NULL);
  }
  Remaining-=Count;
 }
 return(fputc('\n', stdout)!=EOF);
}

/****i* examinedtdesc/PrintChunk *******************************************
*
*   NAME
*       PrintChunk -- Examine one chunk in the text description view.
*
*   FUNCTION
*       Prints NAME and FVER or reads and decodes DTHD. Reports each other
*       chunk as omitted from the text representation.
*
*   INPUTS
*       Reader - Reader positioned at Chunk's payload.
*       Chunk - Exact current chunk extent.
*
*   RESULT
*       TRUE on success, including an opaque chunk intentionally omitted;
*       FALSE on allocation, input, decoding or output failure.
*
****************************************************************************
*
*/
static int PrintChunk(struct Reader *Reader, const struct Chunk *Chunk)
{
 unsigned char *Data;
 int Result;

 if(Chunk->ID==ID_NAME || Chunk->ID==ID_FVER)
 {
  return(PrintStringChunk(Reader, Chunk));
 }
 if(Chunk->ID!=ID_DTHD)
 {
  fprintf(stderr, "Chunk 0x%08lx omitted from text description; use -p to preserve it\n",
          (unsigned long) Chunk->ID);
  return(TRUE);
 }
 if(Chunk->Size<sizeof(struct FileDataTypeHeader))
 {
  return(FALSE);
 }
 Data=malloc(Chunk->Size);
 if(!Data)
 {
  return(FALSE);
 }
 Result=(fread(Data, 1, Chunk->Size, Reader->IH->TheFile)==Chunk->Size &&
         PrintDTHD(Data, Chunk->Size));
 free(Data);
 return(Result);
}

/****i* examinedtdesc/TextChunk ********************************************
*
*   NAME
*       TextChunk -- Select the slot for a text-owned chunk.
*
*   INPUTS
*       Chunks - Text-chunk index.
*       ID - Top-level IFF chunk identifier.
*
*   RESULT
*       Corresponding NAME, FVER or DTHD slot; NULL for an opaque chunk.
*
****************************************************************************
*
*/
static struct Chunk *TextChunk(struct TextChunks *Chunks, uint32_t ID)
{
 switch(ID)
 {
  case ID_NAME: return(&Chunks->Name);
  case ID_FVER: return(&Chunks->Version);
  case ID_DTHD: return(&Chunks->Header);
 }
 return(NULL);
}

/****i* examinedtdesc/IndexForm ********************************************
*
*   NAME
*       IndexForm -- Validate chunk extents and index text-owned chunks.
*
*   FUNCTION
*       Requires exactly one NAME and DTHD and at most one FVER. When Opaque
*       is non-NULL, accepts other chunks and totals their complete spans.
*       Otherwise rejects other chunks in the rebuilt description. No payload
*       is interpreted. Restores the traversal cursor for subsequent use.
*
*   INPUTS
*       Reader - Open DTYP reader at its first chunk.
*       Chunks - Zero-initialized text index.
*       Opaque - Optional destination for the total opaque byte count.
*
*   RESULT
*       TRUE for an unambiguous structurally complete form; FALSE otherwise.
*
****************************************************************************
*
*/
static int IndexForm(struct Reader *Reader, struct TextChunks *Chunks,
                     size_t *Opaque)
{
 struct Chunk Chunk;
 int Status;
 size_t Total=0;

 while((Status=NextChunk(Reader, &Chunk))>0)
 {
  struct Chunk *Slot=TextChunk(Chunks, Chunk.ID);

  if(Slot)
  {
   if(Slot->Span || (Chunk.ID==ID_DTHD &&
                    Chunk.Size<sizeof(struct FileDataTypeHeader)))
   {
    return(FALSE);
   }
   *Slot=Chunk;
  }
  else if(Opaque)
  {
   Total+=Chunk.Span;
  }
  else
  {
   return(FALSE);
  }
 }

 if(Status<0 || !Chunks->Name.Span || !Chunks->Header.Span)
 {
  return(FALSE);
 }
 if(Opaque)
 {
  *Opaque=Total;
 }
 Reader->Next=12;
 return(TRUE);
}

/****i* examinedtdesc/CopyChunk ********************************************
*
*   NAME
*       CopyChunk -- Transfer an exact chunk, including its original padding.
*
*   INPUTS
*       Reader - Open reader containing the indexed chunk.
*       Chunk - Previously validated extent.
*
*   RESULT
*       TRUE after transferring the complete span to stdout; FALSE on I/O
*       error. Uses a fixed-size buffer regardless of payload size.
*
****************************************************************************
*
*/
static int CopyChunk(struct Reader *Reader, const struct Chunk *Chunk)
{
 unsigned char Buffer[4096];
 size_t Remaining=Chunk->Span;

 if(fseek(Reader->IH->TheFile, (long) Chunk->Start, SEEK_SET))
 {
  return(FALSE);
 }
 while(Remaining)
 {
  size_t Count=Remaining<sizeof(Buffer) ? Remaining : sizeof(Buffer);

  if(fread(Buffer, 1, Count, Reader->IH->TheFile)!=Count ||
     fwrite(Buffer, 1, Count, stdout)!=Count)
  {
   return(FALSE);
  }
  Remaining-=Count;
 }
 return(TRUE);
}

/****i* examinedtdesc/Preserve *********************************************
*
*   NAME
*       Preserve -- Reassemble a descriptor with its opaque chunks preserved.
*
*   FUNCTION
*       Validates both top-level chunk sequences before writing. Replaces NAME,
*       FVER and DTHD with chunks from a rebuilt text descriptor; preserves
*       every other original chunk byte-for-byte, including header, payload,
*       alignment byte and relative order. Removes an absent rebuilt FVER or
*       inserts a newly supplied FVER immediately before DTHD. Recomputes the
*       FORM length. Does not execute or validate opaque recognition code.
*
*   INPUTS
*       Original - Original descriptor reader.
*       Rebuilt - Reader of a descriptor containing only text-owned chunks.
*
*   RESULT
*       TRUE after a complete transfer, FALSE on invalid structure, ambiguous
*       text-owned chunks, size overflow or I/O error. On output failure the
*       caller must discard partial stdout output.
*
****************************************************************************
*
*/
static int Preserve(struct Reader *Original, struct Reader *Rebuilt)
{
 struct TextChunks Old={0}, New={0};
 struct Chunk Chunk;
 size_t Opaque;
 uint32_t Header[3];
 size_t TextSize;
 int Status;

 if(!IndexForm(Original, &Old, &Opaque) || !IndexForm(Rebuilt, &New, NULL))
 {
  return(FALSE);
 }

 /* IndexForm counts disjoint spans bounded by the validated input sizes. */
 TextSize=New.Name.Span+New.Version.Span+New.Header.Span;
 if(TextSize>UINT32_MAX-4 || Opaque>UINT32_MAX-4-TextSize)
 {
  return(FALSE);
 }

 Header[0]=Swap32IfLE(ID_FORM);
 Header[1]=Swap32IfLE((uint32_t) (4+TextSize+Opaque));
 Header[2]=Swap32IfLE(ID_DTYP);
#ifdef _WIN32
 if(_setmode(_fileno(stdout), _O_BINARY)==-1)
 {
  return(FALSE);
 }
#endif
 if(fwrite(Header, sizeof(Header), 1, stdout)!=1)
 {
  return(FALSE);
 }

 while((Status=NextChunk(Original, &Chunk))>0)
 {
  struct Chunk *Replacement=TextChunk(&New, Chunk.ID);

  if(Chunk.ID==ID_DTHD && !Old.Version.Span && New.Version.Span &&
     !CopyChunk(Rebuilt, &New.Version))
  {
   return(FALSE);
  }
  if(Replacement)
  {
   if(Replacement->Span && !CopyChunk(Rebuilt, Replacement))
   {
    return(FALSE);
   }
  }
  else if(!CopyChunk(Original, &Chunk))
  {
   return(FALSE);
  }
 }
 return(Status==0);
}

/****i* examinedtdesc/main **************************************************
*
*   NAME
*       main -- Examine or reassemble a DataType descriptor.
*
*   FUNCTION
*       With one pathname, prints a text description and reports omitted
*       chunks on stderr. With -p, combines the original descriptor and a
*       rebuilt text-only descriptor into a binary DTYP form on stdout.
*
*   INPUTS
*       argc - Argument count.
*       argv - Program name and input pathnames, optionally preceded by -p.
*
*   RESULT
*       EXIT_SUCCESS after complete output; EXIT_FAILURE on argument, input,
*       structure, decoding or output errors. Partial stdout output after
*       failure is not a valid result.
*
****************************************************************************
*
*/
int main(int argc, char **argv)
{
 struct Reader Original, Rebuilt;
 struct Chunk Chunk;
 int PreserveMode=(argc==4 && !strcmp(argv[1], "-p"));
 int Result=FALSE;
 int Status;

 if(argc!=2 && !PreserveMode)
 {
  fprintf(stderr, "usage: %s datatypedescriptor\n"
                  "       %s -p original rebuilt > output\n", argv[0], argv[0]);
  return(EXIT_FAILURE);
 }

 if(!OpenReader(&Original, argv[PreserveMode ? 2 : 1]))
 {
  fprintf(stderr, "Could not open a valid DTYP form\n");
  return(EXIT_FAILURE);
 }

 if(PreserveMode)
 {
  if(OpenReader(&Rebuilt, argv[3]))
  {
   Result=Preserve(&Original, &Rebuilt);
   CloseIFF(Rebuilt.IH);
  }
 }
 else
 {
  fprintf(stdout, "# DataTypeDescription for %s\n", argv[1]);
  fprintf(stdout, "# Automatically generated by %s\n\n", argv[0]);
  while((Status=NextChunk(&Original, &Chunk))>0)
  {
   if(!PrintChunk(&Original, &Chunk))
   {
    Status=-1;
    break;
   }
  }
  Result=(Status==0);
 }

 CloseIFF(Original.IH);
 if(fflush(stdout)==EOF || ferror(stdout))
 {
  Result=FALSE;
 }
 if(!Result)
 {
  fprintf(stderr, "Could not complete descriptor %s\n",
          PreserveMode ? "reassembly" : "examination");
 }
 return(Result ? EXIT_SUCCESS : EXIT_FAILURE);
}
