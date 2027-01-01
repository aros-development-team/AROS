/*
    Copyright (C) 2000-2026, The AROS Development Team. All rights reserved.

    Desc: DataTypesDescriptorCreator
*/

#include "createdtdesc.h"
#include "parser.h"

#define DTCD_HUNK_HEADER 1011U

/****i* createdtdesc/main ***************************************************
*
*   NAME
*       main -- Run the DataType descriptor creator.
*
*   FUNCTION
*       Initializes descriptor state from the command line, processes the input
*       for checking or descriptor output, then releases the descriptor state.
*
*   INPUTS
*       argc - Command argument count supplied by the host C runtime.
*       argv - Command argument vector supplied by the host C runtime.
*
*   RESULT
*       EXIT_SUCCESS when initialization, input handling and the selected
*       check/output action succeed, or when -h requests usage. EXIT_FAILURE
*       otherwise.
*
****************************************************************************
*
*/

int main(int argc, char **argv)
{
 struct DTDesc *TheDTDesc;
 int InitResult;
 int RetVal=EXIT_FAILURE;

 InitResult=Init(argc, argv, &TheDTDesc);
 if(InitResult==TRUE)
 {
  if(Work(TheDTDesc))
  {
   RetVal=EXIT_SUCCESS;
  }
 }
 else if(InitResult==DTDESC_HELP)
 {
  RetVal=EXIT_SUCCESS;
 }

 Cleanup(TheDTDesc);

 return(RetVal);
}

/****i* createdtdesc/HandleName *********************************************
*
*   NAME
*       HandleName -- Store the Name field from the current input line.
*
*   FUNCTION
*       Copies the data after Name= into the descriptor Name buffer and makes
*       that buffer the dth_Name string.
*
*   INPUTS
*       TheDTDesc - Descriptor state whose ReadBuffer contains the input line.
*
*   RESULT
*       TRUE on success; FALSE when TheDTDesc is NULL.
*
****************************************************************************
*
*/

int HandleName(struct DTDesc *TheDTDesc)
{
 uint8_t *DataPtr;

 if(!TheDTDesc)
 {
  return(FALSE);
 }

 TheDTDesc->ReadBuffer[READBUFFERSIZE-1]='\0';

 DataPtr=TheDTDesc->ReadBuffer+KeywordLength[Name];

 /*
  *  What, who yells buffer-overflow here?
  */

 strcpy(TheDTDesc->Name, DataPtr);

 TheDTDesc->DTH.dth_Name=TheDTDesc->Name;

 return(TRUE);
}

/****i* createdtdesc/HandleVersion ******************************************
*
*   NAME
*       HandleVersion -- Store the Version field from the current input line.
*
*   FUNCTION
*       Copies the data after Version= into the descriptor Version buffer.
*
*   INPUTS
*       TheDTDesc - Descriptor state whose ReadBuffer contains the input line.
*
*   RESULT
*       TRUE on success; FALSE when TheDTDesc is NULL.
*
****************************************************************************
*
*/

int HandleVersion(struct DTDesc *TheDTDesc)
{
 uint8_t *DataPtr;

 if(!TheDTDesc)
 {
  return(FALSE);
 }

 TheDTDesc->ReadBuffer[READBUFFERSIZE-1]='\0';

 DataPtr=TheDTDesc->ReadBuffer+KeywordLength[Version];

 /*
  *  What, who yells buffer-overflow here?
  */

 strcpy(TheDTDesc->Version, DataPtr);

 return(TRUE);
}

/****i* createdtdesc/HandleBaseName *****************************************
*
*   NAME
*       HandleBaseName -- Store the BaseName field from the current input line.
*
*   FUNCTION
*       Copies the data after BaseName= into the descriptor BaseName buffer and
*       makes that buffer the dth_BaseName string.
*
*   INPUTS
*       TheDTDesc - Descriptor state whose ReadBuffer contains the input line.
*
*   RESULT
*       TRUE on success; FALSE when TheDTDesc is NULL.
*
****************************************************************************
*
*/

int HandleBaseName(struct DTDesc *TheDTDesc)
{
 uint8_t *DataPtr;

 if(!TheDTDesc)
 {
  return(FALSE);
 }

 TheDTDesc->ReadBuffer[READBUFFERSIZE-1]='\0';

 DataPtr=TheDTDesc->ReadBuffer+KeywordLength[BaseName];

 /*
  *  What, who yells buffer-overflow here?
  */

 strcpy(TheDTDesc->BaseName, DataPtr);

 TheDTDesc->DTH.dth_BaseName=TheDTDesc->BaseName;

 return(TRUE);
}

/****i* createdtdesc/HandlePattern ******************************************
*
*   NAME
*       HandlePattern -- Store the Pattern field from the current input line.
*
*   FUNCTION
*       Copies the data after Pattern= into the descriptor Pattern buffer and
*       makes that buffer the dth_Pattern string.
*
*   INPUTS
*       TheDTDesc - Descriptor state whose ReadBuffer contains the input line.
*
*   RESULT
*       TRUE on success; FALSE when TheDTDesc is NULL.
*
****************************************************************************
*
*/

int HandlePattern(struct DTDesc *TheDTDesc)
{
 uint8_t *DataPtr;

 if(!TheDTDesc)
 {
  return(FALSE);
 }

 TheDTDesc->ReadBuffer[READBUFFERSIZE-1]='\0';

 DataPtr=TheDTDesc->ReadBuffer+KeywordLength[Pattern];

 /*
  *  What, who yells buffer-overflow here?
  */

 strcpy(TheDTDesc->Pattern, DataPtr);

 TheDTDesc->DTH.dth_Pattern=TheDTDesc->Pattern;

 return(TRUE);
}

/****i* createdtdesc/ValidateMaskData **************************************
*
*   NAME
*       ValidateMaskData -- Validate the documented Mask= token grammar.
*
*   FUNCTION
*       Accepts quoted bytes, numeric byte values, and the ANY wildcard,
*       separated by spaces or tabs. Numeric values use the normal parser
*       base detection and must fit in one byte.
*
*   INPUTS
*       DataPtr - Mask data after the Mask= keyword.
*
*   RESULT
*       TRUE when the complete mask text matches the documented grammar.
*       FALSE for malformed input or a NULL pointer.
*
****************************************************************************
*
*/

static int ValidateMaskData(const uint8_t *DataPtr)
{
 if(!DataPtr)
 {
  return(FALSE);
 }

 while(*DataPtr)
 {
  while((*DataPtr==' ') || (*DataPtr=='\t'))
  {
   DataPtr++;
  }

  if(!*DataPtr)
  {
   break;
  }

  if(strncmp((const char *) DataPtr, "ANY", 3)==0)
  {
   DataPtr+=3;
  }
  else if(*DataPtr=='\'')
  {
   DataPtr++;

   if(!DataPtr[0] || (DataPtr[1]!='\''))
   {
    return(FALSE);
   }

   DataPtr+=2;
  }
  else
  {
   char *EndPtr;
   unsigned long Value;

   if((*DataPtr<'0') || (*DataPtr>'9'))
   {
    return(FALSE);
   }

   Value=strtoul((const char *) DataPtr, &EndPtr, 0);
   if((EndPtr==(char *) DataPtr) || (Value>255))
   {
    return(FALSE);
   }

   DataPtr=(const uint8_t *) EndPtr;
  }

  if(*DataPtr && (*DataPtr!=' ') && (*DataPtr!='\t'))
  {
   return(FALSE);
  }
 }

 return(TRUE);
}

/****i* createdtdesc/HandleMask *********************************************
*
*   NAME
*       HandleMask -- Parse the recognition mask from the current input line.
*
*   FUNCTION
*       Parses quoted characters, ANY wildcards, and numeric values after
*       Mask=. Whitespace is skipped. Parsed values are appended to the Mask
*       buffer and dth_MaskLen is updated; dth_Mask is then set to that buffer.
*
*   INPUTS
*       TheDTDesc - Descriptor state whose ReadBuffer contains the input line.
*
*   RESULT
*       TRUE on success. FALSE when TheDTDesc is NULL or check-only validation
*       finds malformed mask text.
*
*   NOTES
*       Normal creation keeps the historical behavior of skipping unrecognized
*       mask text. Check-only mode accepts the documented quoted-byte, numeric,
*       and ANY forms only.
*
****************************************************************************
*
*/

int HandleMask(struct DTDesc *TheDTDesc)
{
 uint8_t *DataPtr;
 int i;

 if(!TheDTDesc)
 {
  return(FALSE);
 }

 TheDTDesc->ReadBuffer[READBUFFERSIZE-1]='\0';

 DataPtr=TheDTDesc->ReadBuffer+KeywordLength[Mask];

 if(TheDTDesc->CheckOnly && !ValidateMaskData(DataPtr))
 {
  return(FALSE);
 }

#if 1
 {
  uint8_t *NewDataPtr;
  int done = 0;
  
  TheDTDesc->DTH.dth_MaskLen = 0;
  
  while(!done)
  {
   uint8_t c = *DataPtr++;

   switch(c)
   {
    case '\0':
     done = 1;
     break;
     
    case '\'':
     c = *DataPtr++;
     TheDTDesc->Mask[TheDTDesc->DTH.dth_MaskLen++] = c;
     if (c) c = *DataPtr++;
     if (!c) done = 1;
     break;
     
    case 'A':
     c = *DataPtr++;
     if (!c) done = 1;
     if (c != 'N') break;
     c = *DataPtr++;
     if (!c) done = 1;
     if (c != 'Y') break;
     TheDTDesc->Mask[TheDTDesc->DTH.dth_MaskLen++] = 0xFFFF;
     break;
     
    case ' ':
    case '\t':
     break;
     
    default:
     DataPtr--;
     i = strtol(DataPtr, (char **)(&NewDataPtr), 0);
     if (DataPtr != NewDataPtr)
     {
      DataPtr = NewDataPtr;
      TheDTDesc->Mask[TheDTDesc->DTH.dth_MaskLen++] = i;
     }
     else
     {
      DataPtr++;
     }
     break;
     
   }
  }
 }
 
#else
 TheDTDesc->DTH.dth_MaskLen=(uint16_t) strlen(DataPtr);
 if(!TheDTDesc->DTH.dth_MaskLen)
 {
  return(TRUE);
 }

 for(i=0; i<TheDTDesc->DTH.dth_MaskLen; i++)
 {
  TheDTDesc->Mask[i] = (DataPtr[i]==0xFF) ? 0xFFFF : (uint16_t) DataPtr[i];
 }
#endif

 TheDTDesc->DTH.dth_Mask=TheDTDesc->Mask;

 return(TRUE);
}

/****i* createdtdesc/HandleGroupID ******************************************
*
*   NAME
*       HandleGroupID -- Store a DataType group identifier.
*
*   FUNCTION
*       Uses the first four bytes after GroupID= to construct dth_GroupID. An
*       empty field explicitly selects group ID zero; non-empty group IDs must
*       contain at least four bytes.
*
*   INPUTS
*       TheDTDesc - Descriptor state whose ReadBuffer contains the input line.
*
*   RESULT
*       TRUE for an empty field or when at least four data bytes are present.
*       FALSE when TheDTDesc is NULL or a non-empty field is shorter than four
*       bytes.
*
****************************************************************************
*
*/

int HandleGroupID(struct DTDesc *TheDTDesc)
{
 const uint8_t *DataPtr;

 if(!TheDTDesc)
 {
  return(FALSE);
 }

 TheDTDesc->ReadBuffer[READBUFFERSIZE-1]='\0';

 DataPtr=TheDTDesc->ReadBuffer+KeywordLength[GroupID];

 if(!DataPtr[0])
 {
  TheDTDesc->DTH.dth_GroupID=0;
  return(TRUE);
 }

 if(!(DataPtr[1] && DataPtr[2] && DataPtr[3]))
 {
  return(FALSE);
 }

 TheDTDesc->DTH.dth_GroupID=MAKE_ID(DataPtr[0], DataPtr[1], DataPtr[2], DataPtr[3]);

 return(TRUE);
}

/****i* createdtdesc/HandleID ***********************************************
*
*   NAME
*       HandleID -- Store a DataType identifier of up to four characters.
*
*   FUNCTION
*       Uses the first four bytes after ID= to construct dth_ID. Shorter
*       identifiers are padded with zero bytes, including an empty field which
*       represents ID zero as emitted by examinedtdesc. Additional bytes after
*       the first four are ignored.
*
*   INPUTS
*       TheDTDesc - Descriptor state whose ReadBuffer contains the input line.
*
*   RESULT
*       TRUE for any field value when TheDTDesc is valid. FALSE only when
*       TheDTDesc is NULL.
*
****************************************************************************
*
*/

int HandleID(struct DTDesc *TheDTDesc)
{
 const uint8_t *DataPtr;
 uint8_t IDBytes[4] = { 0, 0, 0, 0 };
 int i;

 if(!TheDTDesc)
 {
  return(FALSE);
 }

 TheDTDesc->ReadBuffer[READBUFFERSIZE-1]='\0';

 DataPtr=TheDTDesc->ReadBuffer+KeywordLength[ID];

 for(i=0; (i<4) && DataPtr[i]; i++)
 {
  IDBytes[i]=DataPtr[i];
 }

 TheDTDesc->DTH.dth_ID=MAKE_ID(IDBytes[0], IDBytes[1], IDBytes[2], IDBytes[3]);

 return(TRUE);
}

/****i* createdtdesc/HandleFlags ********************************************
*
*   NAME
*       HandleFlags -- Parse supported DataType flags from the current line.
*
*   FUNCTION
*       Clears dth_Flags, scans the data after Flags= for the supported flag
*       names, and ORs the corresponding values into dth_Flags. Normal creation
*       skips other text. Check-only mode requires exact comma-separated flag
*       names and rejects duplicates or more than one of DTF_ASCII,
*       DTF_IFF and DTF_MISC. DTF_BINARY may accompany any one of them.
*
*   INPUTS
*       TheDTDesc - Descriptor state whose ReadBuffer contains the input line.
*
*   RESULT
*       TRUE on success. FALSE when TheDTDesc is NULL or check-only validation
*       finds malformed flag text.
*
****************************************************************************
*
*/

int HandleFlags(struct DTDesc *TheDTDesc)
{
 uint8_t *DataPtr;
 long Len;
 int i;

 const char *TheFlags[] =
 {
  "DTF_BINARY",
  "DTF_ASCII",
  "DTF_IFF",
  "DTF_MISC",
  "DTF_CASE",
  "DTF_SYSTEM1"
 };

 const int FlagLength[] =
 {
  10,
  9,
  7,
  8,
  8,
  11
 };

 const int NumFlags=6;

 const uint16_t FlagValues[] =
 {
  0x0000,
  0x0001,
  0x0002,
  0x0003,
  0x0010,
  0x1000
 };

 if(!TheDTDesc)
 {
  return(FALSE);
 }

 TheDTDesc->ReadBuffer[READBUFFERSIZE-1]='\0';

 DataPtr=TheDTDesc->ReadBuffer+KeywordLength[Flags];

 TheDTDesc->DTH.dth_Flags=0;

 Len=strlen(DataPtr);

 if(TheDTDesc->CheckOnly)
 {
  const uint8_t *FlagPtr=DataPtr;
  unsigned int SeenFlags=0;
  int SeenType=FALSE;

  while(*FlagPtr)
  {
   const uint8_t *EndPtr=FlagPtr;
   int TokenLen;
   int Match=-1;

   while(*EndPtr && (*EndPtr!=','))
   {
    EndPtr++;
   }

   TokenLen=(int) (EndPtr-FlagPtr);
   if(!TokenLen)
   {
    return(FALSE);
   }

   for(i=0; i<NumFlags; i++)
   {
    if((TokenLen==FlagLength[i]) &&
       (strncmp(TheFlags[i], (const char *) FlagPtr, TokenLen)==0))
    {
     Match=i;
     break;
    }
   }

   if(Match<0)
   {
    return(FALSE);
   }

   if(SeenFlags & (1U << Match))
   {
    return(FALSE);
   }
   SeenFlags |= (1U << Match);

   if((Match>=1) && (Match<=3))
   {
    if(SeenType)
    {
     return(FALSE);
    }
    SeenType=TRUE;
   }

   if(!*EndPtr)
   {
    break;
   }

   FlagPtr=EndPtr+1;
   if(!*FlagPtr)
   {
    return(FALSE);
   }
  }
 }

 if(!Len)
 {
  return(TRUE);
 }

 while(Len>0)
 {
  for(i=0; i<NumFlags; i++)
  {
   if(Len<FlagLength[i])
   {
    continue;
   }

   if(strncmp(TheFlags[i], DataPtr, FlagLength[i])==0)
   {
    TheDTDesc->DTH.dth_Flags |= FlagValues[i];

    Len-=(FlagLength[i]-1);
    DataPtr+=(FlagLength[i]-1);

    break;
   }
  }

  Len--;
  DataPtr++;
 }

 return(TRUE);
}

/****i* createdtdesc/HandlePriority *****************************************
*
*   NAME
*       HandlePriority -- Store the decimal DataType priority.
*
*   FUNCTION
*       Parses the data after Priority= with strtoul() in base 10 and stores
*       the result in the 16-bit dth_Priority field. Check-only mode accepts
*       decimal digits with an optional leading minus in the runtime
*       node-priority range.
*
*   INPUTS
*       TheDTDesc - Descriptor state whose ReadBuffer contains the input line.
*
*   RESULT
*       TRUE on success. FALSE when TheDTDesc is NULL or a check-only priority
*       is not a complete decimal value in the supported range.
*
*   NOTES
*       Normal creation keeps the historical conversion behavior. Check-only
*       validation accepts values from -128 through 127, matching the range used
*       when AddDataTypes assigns dth_Priority to Node.ln_Pri.
*
****************************************************************************
*
*/

int HandlePriority(struct DTDesc *TheDTDesc)
{
 uint8_t *DataPtr;
 unsigned long Pri;

 if(!TheDTDesc)
 {
  return(FALSE);
 }

 TheDTDesc->ReadBuffer[READBUFFERSIZE-1]='\0';

 DataPtr=TheDTDesc->ReadBuffer+KeywordLength[Priority];

 if(TheDTDesc->CheckOnly)
 {
  const uint8_t *CheckPtr=DataPtr;
  long SignedPri;

  if(*CheckPtr=='-')
  {
   CheckPtr++;
  }

  if(!*CheckPtr)
  {
   return(FALSE);
  }

  while(*CheckPtr)
  {
   if((*CheckPtr<'0') || (*CheckPtr>'9'))
   {
    return(FALSE);
   }
   CheckPtr++;
  }

  SignedPri=strtol((const char *) DataPtr, NULL, 10);
  if((SignedPri < -128L) || (SignedPri > 127L))
  {
   return(FALSE);
  }
 }

 Pri=strtoul(DataPtr, NULL, 10);

 TheDTDesc->DTH.dth_Priority=(uint16_t) Pri;

 return(TRUE);
}

/****i* createdtdesc/HandleLine *********************************************
*
*   NAME
*       HandleLine -- Dispatch one DataTypeDescription input line.
*
*   FUNCTION
*       Compares ReadBuffer with the known Keyword= prefixes and calls the
*       corresponding field handler for the first match. Normal creation ignores
*       lines with no known prefix. Check-only mode accepts only empty lines,
*       comments beginning with '#', and known keywords.
*
*   INPUTS
*       TheDTDesc - Descriptor state containing the current input line.
*
*   RESULT
*       The matched handler result, TRUE for an ignored line in normal creation,
*       or FALSE when TheDTDesc is NULL or check-only mode sees unknown text.
*
****************************************************************************
*
*/

int HandleLine(struct DTDesc *TheDTDesc)
{
 int RetVal;
 int i;

 if(!TheDTDesc)
 {
  return(FALSE);
 }

 RetVal=TRUE;

 for(i=0; i<NumKeywords; i++)
 {
  if(strncmp(TheDTDesc->ReadBuffer, Keywords[i], KeywordLength[i])==0)
  {
   RetVal=KeywordHandler[i](TheDTDesc);

   break;
  }
 }

 if((i==NumKeywords) && TheDTDesc->CheckOnly &&
    TheDTDesc->ReadBuffer[0] && (TheDTDesc->ReadBuffer[0]!='#'))
 {
  return(FALSE);
 }

 return(RetVal);
}

/****i* createdtdesc/ValidateDescription ***********************************
*
*   NAME
*       ValidateDescription -- Validate required description fields.
*
*   FUNCTION
*       Checks the common required-field contract for both validation and
*       descriptor output without creating an output file.
*
*   INPUTS
*       TheDTDesc - Parsed descriptor state.
*
*   RESULT
*       TRUE when Name and BaseName are present and non-empty. FALSE otherwise.
*
****************************************************************************
*
*/

static int ValidateDescription(const struct DTDesc *TheDTDesc)
{
 if(!TheDTDesc)
 {
  return(FALSE);
 }

 if(!TheDTDesc->Name[0] || !TheDTDesc->BaseName[0])
 {
  return(FALSE);
 }

 return(TRUE);
}

/****i* createdtdesc/Work ***************************************************
*
*   NAME
*       Work -- Parse the input stream and perform the selected action.
*
*   FUNCTION
*       Reads complete text lines of at most READBUFFERSIZE-1 bytes, excluding
*       the newline. A final line without a newline is accepted. Each line is
*       NUL-terminated before dispatch. Embedded NUL bytes, longer lines and
*       stream read errors fail before descriptor output. Check-only mode
*       validates required fields without writing a descriptor.
*
*   INPUTS
*       TheDTDesc - Initialized descriptor state and input stream.
*
*   RESULT
*       TRUE when parsing and the selected check/output action succeed. FALSE
*       for invalid state, invalid input, read error, field validation failure,
*       or output failure.
*
*   NOTES
*       An input failure leaves any existing output untouched. Carriage returns
*       are not stripped; the historical text parser's semantics are retained.
*
****************************************************************************
*
*/

int Work(struct DTDesc *TheDTDesc)
{
 size_t Len=0;
 int Ch;

 if(!TheDTDesc)
 {
  return(FALSE);
 }

 while((Ch=fgetc(TheDTDesc->Input))!=EOF)
 {
  if(Ch=='\n')
  {
   TheDTDesc->ReadBuffer[Len]='\0';
   if(!HandleLine(TheDTDesc))
   {
    return(FALSE);
   }
   Len=0;
  }
  else
  {
   if(!Ch || (Len==READBUFFERSIZE-1))
   {
    return(FALSE);
   }
   TheDTDesc->ReadBuffer[Len++]=(uint8_t) Ch;
  }
 }

 if(ferror(TheDTDesc->Input))
 {
  return(FALSE);
 }

 if(Len)
 {
  TheDTDesc->ReadBuffer[Len]='\0';
  if(!HandleLine(TheDTDesc))
  {
   return(FALSE);
  }
 }

 if(TheDTDesc->CheckOnly)
 {
  return(ValidateDescription(TheDTDesc));
 }

 return(WriteOutDTD(TheDTDesc));
}

/****i* createdtdesc/WriteOutDTD ********************************************
*
*   NAME
*       WriteOutDTD -- Write the parsed descriptor as an IFF FORM DTYP file.
*
*   FUNCTION
*       Requires non-empty Name and BaseName fields, supplies #? when Pattern is
*       empty, and writes NAME, optional FVER, DTHD, and optional DTCD chunks to
*       OutputName. When DTCD input is requested, the complete file is read and
*       must begin with HUNK_HEADER before OutputName is created. DTHD numeric
*       fields and mask words are converted to the descriptor file byte order.
*
*   INPUTS
*       TheDTDesc - Parsed descriptor state and output pathname.
*
*   RESULT
*       TRUE when the descriptor is written; FALSE on descriptor validation, DTCD
*       input, output open, chunk, or data-write failure.
*
*   NOTES
*       The mask words in TheDTDesc are byte-swapped in place when required.
*       DTCD validation checks the exact buffered payload later embedded; the
*       AROS segment loader owns complete executable-format validation when the
*       descriptor is used.
*       Detected output-write failures remove the invocation-owned OutputName.
*       NewIFF() owns cleanup if its initial FORM header cannot be written.
*
****************************************************************************
*
*/

int WriteOutDTD(struct DTDesc *TheDTDesc)
{
 struct IFFHandle *IH;
 struct FileDataTypeHeader FileDTH;
 void *DTCDdata = NULL;
 size_t DTCDsize = 0;
 int i;

 if(!ValidateDescription(TheDTDesc))
 {
  return(FALSE);
 }

#if 0
 if(TheDTDesc->DTH.dth_MaskLen==0)
 {
  return(FALSE);
 }
#endif

 if(strlen(TheDTDesc->Pattern)==0)
 {
  TheDTDesc->Pattern[0]='#';
  TheDTDesc->Pattern[1]='?';
  TheDTDesc->Pattern[2]='\0';
  TheDTDesc->DTH.dth_Pattern=TheDTDesc->Pattern;
 }

 if(TheDTDesc->DTCD)
 {
  uint32_t HunkHeader;
  FILE *dtcdInput;

  /*
   * DTCD names are explicit read-only inputs; following the named path is the
   * requested operation. Validation is performed on the bytes read here.
   */
  dtcdInput=fopen(TheDTDesc->DTCD, "rb"); /* Flawfinder: ignore */

  if(!dtcdInput)
  {
   return(FALSE);
  }

  DTCDsize=FileSize(dtcdInput);
  if(DTCDsize<sizeof(HunkHeader))
  {
   fclose(dtcdInput);
   return(FALSE);
  }

  DTCDdata=malloc(DTCDsize);
  if(!DTCDdata)
  {
   fclose(dtcdInput);
   return(FALSE);
  }

  if(fread(DTCDdata, 1, DTCDsize, dtcdInput)!=DTCDsize)
  {
   free(DTCDdata);
   fclose(dtcdInput);
   return(FALSE);
  }
  fclose(dtcdInput);

  memcpy(&HunkHeader, DTCDdata, sizeof(HunkHeader));
  if(Swap32IfLE(HunkHeader)!=DTCD_HUNK_HEADER)
  {
   free(DTCDdata);
   return(FALSE);
  }
 }

 IH=NewIFF(TheDTDesc->OutputName, MAKE_ID('D','T','Y','P'));
 if(!IH)
 {
  free(DTCDdata);
  return(FALSE);
 }

 if(!NewChunk(IH, MAKE_ID('N','A','M','E')))
 {
  free(DTCDdata);
  CloseIFF(IH);
  remove(TheDTDesc->OutputName);
  return(FALSE);
 }

 if(WriteChunkData(IH, TheDTDesc->Name, (strlen(TheDTDesc->Name)+1))<=0)
 {
  EndChunk(IH);
  free(DTCDdata);
  CloseIFF(IH);
  remove(TheDTDesc->OutputName);
  return(FALSE);
 }

 EndChunk(IH);

 if(strlen(TheDTDesc->Version) > 0)
 {
  if(!NewChunk(IH, MAKE_ID('F','V','E','R')))
  {
   free(DTCDdata);
   CloseIFF(IH);
   remove(TheDTDesc->OutputName);
   return(FALSE);
  }

  if(WriteChunkData(IH, TheDTDesc->Version, (strlen(TheDTDesc->Version)+1))<=0)
  {
   EndChunk(IH);
   free(DTCDdata);
   CloseIFF(IH);
   remove(TheDTDesc->OutputName);
   return(FALSE);
  }

  EndChunk(IH);
 }

 if(!NewChunk(IH, MAKE_ID('D','T','H','D')))
 {
  free(DTCDdata);
  CloseIFF(IH);
  remove(TheDTDesc->OutputName);
  return(FALSE);
 }

 //ASSERT((sizeof(struct FileDataTypeHeader) & 1) == 0);
 if (TheDTDesc->DTH.dth_MaskLen > 0)
 {
  // Write the mask directly after the header to preserve its word alignment.
  FileDTH.dth_Mask     = (((unsigned int) sizeof(struct FileDataTypeHeader)));
  FileDTH.dth_Name     = (((unsigned int) FileDTH.dth_Mask) + (TheDTDesc->DTH.dth_MaskLen << 1));
  FileDTH.dth_Mask     = Swap32IfLE(((uint32_t) FileDTH.dth_Mask));
 }
 else
 {
  FileDTH.dth_Mask     = 0;
  FileDTH.dth_Name     = (((unsigned int) sizeof(struct FileDataTypeHeader)));
 }
 FileDTH.dth_BaseName = (((unsigned int) FileDTH.dth_Name) + strlen(TheDTDesc->DTH.dth_Name) + 1);
 FileDTH.dth_Pattern  = (((unsigned int) FileDTH.dth_BaseName) + strlen(TheDTDesc->DTH.dth_BaseName) + 1);
 FileDTH.dth_GroupID  = TheDTDesc->DTH.dth_GroupID;
 FileDTH.dth_ID       = TheDTDesc->DTH.dth_ID;
 FileDTH.dth_MaskLen  = TheDTDesc->DTH.dth_MaskLen;
 FileDTH.dth_Pad      = TheDTDesc->DTH.dth_Pad;
 FileDTH.dth_Flags    = TheDTDesc->DTH.dth_Flags;
 FileDTH.dth_Priority = TheDTDesc->DTH.dth_Priority;

 FileDTH.dth_Name     = Swap32IfLE(((uint32_t) FileDTH.dth_Name));
 FileDTH.dth_BaseName = Swap32IfLE(((uint32_t) FileDTH.dth_BaseName));
 FileDTH.dth_Pattern  = Swap32IfLE(((uint32_t) FileDTH.dth_Pattern));
 FileDTH.dth_GroupID  = Swap32IfLE(FileDTH.dth_GroupID);
 FileDTH.dth_ID       = Swap32IfLE(FileDTH.dth_ID);
 FileDTH.dth_MaskLen  = Swap16IfLE(FileDTH.dth_MaskLen);
 FileDTH.dth_Pad      = Swap16IfLE(FileDTH.dth_Pad);
 FileDTH.dth_Flags    = Swap16IfLE(FileDTH.dth_Flags);
 FileDTH.dth_Priority = Swap16IfLE(FileDTH.dth_Priority);

 if(WriteChunkData(IH, (char *) &FileDTH, sizeof(struct FileDataTypeHeader))<=0)
 {
  EndChunk(IH);
  free(DTCDdata);
  CloseIFF(IH);
  remove(TheDTDesc->OutputName);
  return(FALSE);
 }

 if (TheDTDesc->DTH.dth_MaskLen)
 {
  for(i=0; i<TheDTDesc->DTH.dth_MaskLen; i++)
  {
   TheDTDesc->DTH.dth_Mask[i]=Swap16IfLE(TheDTDesc->DTH.dth_Mask[i]);
  }

  if(WriteChunkData(IH, (char *) TheDTDesc->DTH.dth_Mask, TheDTDesc->DTH.dth_MaskLen << 1)<=0)
  {
   EndChunk(IH);
   free(DTCDdata);
   CloseIFF(IH);
   remove(TheDTDesc->OutputName);
   return(FALSE);
  }
 }

 if(WriteChunkData(IH, TheDTDesc->DTH.dth_Name, (strlen(TheDTDesc->DTH.dth_Name) + 1))<=0)
 {
  EndChunk(IH);
  free(DTCDdata);
  CloseIFF(IH);
  remove(TheDTDesc->OutputName);
  return(FALSE);
 }

 if(WriteChunkData(IH, TheDTDesc->DTH.dth_BaseName, (strlen(TheDTDesc->DTH.dth_BaseName) + 1))<=0)
 {
  EndChunk(IH);
  free(DTCDdata);
  CloseIFF(IH);
  remove(TheDTDesc->OutputName);
  return(FALSE);
 }

 if(WriteChunkData(IH, TheDTDesc->DTH.dth_Pattern, (strlen(TheDTDesc->DTH.dth_Pattern) + 1))<=0)
 {
  EndChunk(IH);
  free(DTCDdata);
  CloseIFF(IH);
  remove(TheDTDesc->OutputName);
  return(FALSE);
 }
 
 EndChunk(IH);

 if(DTCDdata)
 {
  if(!NewChunk(IH, MAKE_ID('D','T','C','D')))
  {
   free(DTCDdata);
   CloseIFF(IH);
   remove(TheDTDesc->OutputName);
   return(FALSE);
  }

  if(WriteChunkData(IH, DTCDdata, DTCDsize)<=0)
  {
   EndChunk(IH);
   free(DTCDdata);
   CloseIFF(IH);
   remove(TheDTDesc->OutputName);
   return(FALSE);
  }
  free(DTCDdata);
  EndChunk(IH);
 }
 CloseIFF(IH);

 return(TRUE);
}

/****i* createdtdesc/Init ***************************************************
*
*   NAME
*       Init -- Allocate and initialize descriptor-creator state.
*
*   FUNCTION
*       Allocates a zeroed DTDesc, records the program name, selects stdin and
*       the Name buffer as the initial input and output choices, parses command
*       arguments, and opens the selected input file unless help was requested.
*
*   INPUTS
*       argc      - Command argument count.
*       argv      - Command argument vector; must not be NULL.
*       TheDTDesc - Receives the allocated descriptor state; must not be NULL.
*
*   RESULT
*       TRUE when argument parsing and input opening succeed; DTDESC_HELP when
*       ParseArgs() handled -h; FALSE on initialization failure. After allocation,
*       *TheDTDesc remains available for Cleanup().
*
****************************************************************************
*
*/

int Init(int argc, char **argv, struct DTDesc **TheDTDesc)
{
 struct DTDesc *NewDTDesc;
 int RetVal;

 if(!(argv && TheDTDesc))
 {
  return(FALSE);
 }

 *TheDTDesc=NULL;

 NewDTDesc=(struct DTDesc *) malloc(sizeof(struct DTDesc));
 if(!NewDTDesc)
 {
  return(FALSE);
 }

 *TheDTDesc=NewDTDesc;

 memset(NewDTDesc, '\0', sizeof(struct DTDesc));

 NewDTDesc->ProgName=argv[0];
 NewDTDesc->Input=stdin;
 NewDTDesc->OutputName=NewDTDesc->Name;

 RetVal=ParseArgs(argc, argv, NewDTDesc);
 if(RetVal!=TRUE)
 {
  return(RetVal);
 }

 if(!OpenInput(NewDTDesc))
 {
  return(FALSE);
 }

 return(TRUE);
}

/****i* createdtdesc/OpenInput **********************************************
*
*   NAME
*       OpenInput -- Open the selected DataTypeDescription input file.
*
*   FUNCTION
*       Opens InputName for text input when a name was supplied. If no input
*       name was supplied, the existing stdin selection is retained.
*
*   INPUTS
*       TheDTDesc - Descriptor state containing InputName and Input.
*
*   RESULT
*       TRUE when no file is required or the file opens successfully. FALSE for
*       a NULL state or a failed fopen(); after an open failure Input is reset
*       to stdin.
*
****************************************************************************
*
*/

int OpenInput(struct DTDesc *TheDTDesc)
{

 if(!TheDTDesc)
 {
  return(FALSE);
 }

 if(TheDTDesc->InputName)
 {
  TheDTDesc->Input=fopen(TheDTDesc->InputName, "r");
  if(!TheDTDesc->Input)
  {
   TheDTDesc->Input=stdin;

   return(FALSE);
  }
 }

 return(TRUE);
}

/****i* createdtdesc/ParseArgs **********************************************
*
*   NAME
*       ParseArgs -- Parse createdtdesc command-line arguments.
*
*   FUNCTION
*       Processes -c, -o and -m options, displays usage for -h, and stores other
*       arguments as InputName. -c selects check-only mode and cannot be combined
*       with output or DTCD options. A later non-option argument replaces an
*       earlier InputName. -h returns help immediately when encountered.
*
*   INPUTS
*       argc      - Command argument count.
*       argv      - Command argument vector; must not be NULL.
*       TheDTDesc - Descriptor state to update; must not be NULL.
*
*   RESULT
*       TRUE after normal parsing; DTDESC_HELP after displaying usage for -h;
*       FALSE for invalid pointers, a missing -o/-m value, or an invalid
*       check-only option combination.
*
****************************************************************************
*
*/

int ParseArgs(int argc, char **argv, struct DTDesc *TheDTDesc)
{
 int i;

 if(!(argv && TheDTDesc))
 {
  return(FALSE);
 }

 for(i=1; i<argc; i++)
 {
  if(strcmp(argv[i], "-c") == 0)
  {
   TheDTDesc->CheckOnly=TRUE;
  }
  else if(strcmp(argv[i], "-o") == 0)
  {
   if(++i >= argc)
   {
    Usage(TheDTDesc->ProgName);

    return(FALSE);
   }

   TheDTDesc->OutputName=argv[i];
  }
  else if(strcmp(argv[i], "-m") == 0)
  {
   if(++i >= argc)
   {
    Usage(TheDTDesc->ProgName);

    return(FALSE);
   }
   TheDTDesc->DTCD=argv[i];
  }
  else if(strcmp(argv[i], "-h") == 0)
  {
   Usage(TheDTDesc->ProgName);

   return(DTDESC_HELP);
  }
  else
  {
   TheDTDesc->InputName=argv[i];
  }
 }

 if(TheDTDesc->CheckOnly &&
    ((TheDTDesc->OutputName!=(char *) TheDTDesc->Name) || TheDTDesc->DTCD))
 {
  Usage(TheDTDesc->ProgName);
  return(FALSE);
 }

 return(TRUE);
}

/****i* createdtdesc/Usage **************************************************
*
*   NAME
*       Usage -- Print the createdtdesc command syntax.
*
*   FUNCTION
*       Writes the normal and check-only usage forms to stderr, using the
*       supplied program name or createdtdesc when ProgName is NULL.
*
*   INPUTS
*       ProgName - Program name to display, or NULL for the default name.
*
****************************************************************************
*
*/

void Usage(char *ProgName)
{
 char DefaultName[]="createdtdesc";
 char *NamePtr;

 NamePtr = ProgName ? ProgName : DefaultName;

 fprintf(stderr, "\n"
                 "usage: %s [-o <Output-Name>] [-m <DTCD HUNK binary>] [Input-Name]\n"
                 "       %s -c [Input-Name]\n"
                 "\n",
        NamePtr, NamePtr);
}

/****i* createdtdesc/Cleanup ************************************************
*
*   NAME
*       Cleanup -- Release descriptor-creator state.
*
*   FUNCTION
*       Closes an input stream owned by the descriptor state when it is not
*       stdin, then frees the DTDesc allocation.
*
*   INPUTS
*       TheDTDesc - Descriptor state to release; NULL is accepted.
*
****************************************************************************
*
*/

void Cleanup(struct DTDesc *TheDTDesc)
{
 if(TheDTDesc)
 {
  if((TheDTDesc->Input!=NULL) && (TheDTDesc->Input!=stdin))
  {
   fclose(TheDTDesc->Input);
  }

  free((void *) TheDTDesc);
 }
}


