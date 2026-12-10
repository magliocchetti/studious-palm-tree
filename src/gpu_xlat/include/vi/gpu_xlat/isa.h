#pragma once
// RDNA2 ISA table model (Track B2, vi_gpu_xlat).
//
// The tables are GENERATED at build time by tools/gen_rdna2_tables.py from AMD's machine-readable ISA XML
// (third_party/amd_isa_xml/amdgpu_isa_rdna2.xml: MIT, "AMD Public Use", TOFU-pinned in config/deps.lock.json).
// Schema: third_party/GPUOpen-Tools__isa_spec_manager/documentation/spec_documentation.md. The generated
// rdna2_isa_tables.inc lives in the BUILD tree and is never committed (licence gate, PHASE1_DESIGN.md
// b2_decoder (1)). When the XML is absent, rdna2_tables() returns nullptr and every decode fails with
// kTablesUnavailable.
//
// The generator reads the FieldId and OperandTypeId enumerator lists from THIS header (between the
// VI_ISA_*_BEGIN/END markers, one enumerator per line), so an XML that introduces a new field or operand
// type fails generation with a clear message instead of decoding silently wrong.
#include <cstdint>
#include <span>

namespace vi::gpu_xlat::isa {

inline constexpr char kTablesUnavailable[] = "ISA tables unavailable: run tools/fetch_deps.py";

// Microcode field names (<Encoding><MicrocodeFormat><BitMap><Field><FieldName>).
// VI_ISA_FIELD_IDS_BEGIN
enum class FieldId : uint8_t {
  None,
  A16,
  ABS,
  ADDR,
  ATTR,
  ATTRCHAN,
  BANK_MASK,
  BOUND_CTRL,
  CLAMP,
  COMPR,
  D16,
  DA,
  DATA,
  DATA0,
  DATA1,
  DIM,
  DLC,
  DMASK,
  DONE,
  DPP_CTRL,
  DST_SEL,
  DST_UNUSED,
  EN,
  ENCODING,
  FI,
  FORMAT,
  GDS,
  GLC,
  IDXEN,
  LANE_SEL_0,
  LANE_SEL_1,
  LANE_SEL_2,
  LANE_SEL_3,
  LANE_SEL_4,
  LANE_SEL_5,
  LANE_SEL_6,
  LANE_SEL_7,
  LDS,
  LITERAL,
  LWE,
  NEG,
  NEG_HI,
  NSA,
  OFFEN,
  OFFSET,
  OFFSET0,
  OFFSET1,
  OMOD,
  OP,
  OP_SEL,
  OP_SEL_HI,
  OP_SEL_HI_2,
  R128,
  ROW_MASK,
  S0,
  S1,
  SADDR,
  SBASE,
  SD,
  SDATA,
  SDST,
  SEG,
  SIMM16,
  SLC,
  SOFFSET,
  SRC0,
  SRC0_ABS,
  SRC0_NEG,
  SRC0_SEL,
  SRC0_SEXT,
  SRC1,
  SRC1_ABS,
  SRC1_NEG,
  SRC1_SEL,
  SRC1_SEXT,
  SRC2,
  SRSRC,
  SSAMP,
  SSRC0,
  SSRC1,
  TFE,
  TGT,
  UNORM,
  VADDR,
  VADDRA,
  VADDRB,
  VADDRC,
  VADDRD,
  VADDRE,
  VADDRF,
  VADDRG,
  VADDRH,
  VADDRI,
  VADDRJ,
  VADDRK,
  VADDRL,
  VDATA,
  VDST,
  VM,
  VSRC,
  VSRC0,
  VSRC1,
  VSRC2,
  VSRC3,
};
// VI_ISA_FIELD_IDS_END

// Operand types (<OperandTypes><OperandType><OperandTypeName>). Tables::operand_types is indexed by this enum.
// VI_ISA_OPERAND_TYPES_BEGIN
enum class OperandTypeId : uint8_t {
  None,
  OPR_ATTR,
  OPR_CLAUSE,
  OPR_DSMEM,
  OPR_EXEC,
  OPR_FLAT_SCRATCH,
  OPR_GPUMEM,
  OPR_HWREG,
  OPR_LABEL,
  OPR_PARAM,
  OPR_PC,
  OPR_SDST,
  OPR_SDST_EXEC,
  OPR_SDST_M0,
  OPR_SENDMSG,
  OPR_SIMM16,
  OPR_SIMM32,
  OPR_SMEM_OFFSET,
  OPR_SRC,
  OPR_SRC_NOLDS,
  OPR_SRC_SIMPLE,
  OPR_SRC_VGPR,
  OPR_SREG,
  OPR_SREG_M0_INL,
  OPR_SREG_NONULL,
  OPR_SSRC,
  OPR_SSRC_LANESEL,
  OPR_SSRC_NOLDS,
  OPR_SSRC_SPECIAL_SCC,
  OPR_TGT,
  OPR_VCC,
  OPR_VERSION,
  OPR_VGPR,
  OPR_VGPR_OR_LDS,
  OPR_WAITCNT,
  OPR_WAITCNT_DEPCTR,
};
// VI_ISA_OPERAND_TYPES_END
inline constexpr unsigned kOperandTypeCount = static_cast<unsigned>(OperandTypeId::OPR_WAITCNT_DEPCTR) + 1;

// Encoding family and variant. The generator maps every XML <EncodingName> through a reviewed table
// (ENCODING_CLASSES in tools/gen_rdna2_tables.py) and refuses names it does not know.
enum class Family : uint8_t {
  SOP1, SOPC, SOPP, SOPK, SOP2, SMEM, VOP1, VOPC, VOP2, VINTRP, VOP3, VOP3P,
  DS, MUBUF, MTBUF, MIMG, EXP, FLAT, GLOBAL, SCRATCH,
};
enum class Variant : uint8_t { Base, Literal, Sdwa, Dpp8, Dpp16, Nsa };

// A field's bit layout: ranges concatenated least-significant first (XML <Range Order>), then shifted left by
// pad_bits and OR-ed with pad_value (XML <Padding>, e.g. SMEM SBASE holds bits [6:1] of an SGPR pair).
struct BitRange {
  uint8_t offset;  // bit offset inside the whole instruction (dword 0 = bits 0..31, dword 1 = 32..63, ...)
  uint8_t count;   // 1..32
};
struct Field {
  FieldId id;
  uint8_t nranges;
  BitRange ranges[2];
  uint8_t pad_bits;
  uint8_t pad_value;
};

// Encoding conditions are conjunctions of field tests (the XML's <CondtionExpression> trees in RDNA2 only
// use ==, !=, &&, .within and .notwithin over the encoding's own fields; the generator refuses anything else).
enum class CondOp : uint8_t { Eq, Ne, In, NotIn };
struct CondClause {
  FieldId field;
  CondOp op;
  uint8_t nvalues;
  uint16_t values[6];
};
struct Condition {
  const char* name;
  uint16_t first_clause;
  uint8_t nclauses;  // 0 = always true
};
inline constexpr uint16_t kConditionAlways = 0xFFFF;  // InstEncoding::condition when the encoding defines none

struct Encoding {
  const char* name;
  Family family;
  Variant variant;
  bool sdst;          // VOP3B / SDWAB style: carries a scalar destination field
  int16_t order;      // XML Order: decode priority (encodings[] is sorted by it)
  uint8_t bits;       // 32..160
  uint32_t match_mask;  // first-dword identifier mask OR-ed with the OP bits that lie in the first dword
  uint16_t first_identifier, nidentifiers;  // sorted first-dword identifiers (identifiers[])
  uint16_t first_field;
  uint8_t nfields;
  uint16_t first_condition;
  uint8_t nconditions;
  uint16_t first_inst_encoding, ninst_encodings;  // inst_encodings[] slice, sorted by opcode
};

// Instruction flags (XML <InstructionFlags> plus the ATOMIC functional subgroup).
namespace inst_flag {
inline constexpr uint16_t Branch = 1u << 0;
inline constexpr uint16_t ConditionalBranch = 1u << 1;
inline constexpr uint16_t IndirectBranch = 1u << 2;
inline constexpr uint16_t ProgramTerminator = 1u << 3;
inline constexpr uint16_t ImmediatelyExecuted = 1u << 4;
inline constexpr uint16_t Atomic = 1u << 5;
}  // namespace inst_flag

struct InstructionInfo {
  const char* name;        // XML <InstructionName>, upper case (e.g. "V_ADD_CO_U32")
  uint16_t flags;          // inst_flag::*
  const char* group;       // <FunctionalGroup><Name>, e.g. "VALU"
  const char* subgroups;   // '|'-joined <Subgroup> names
};

namespace operand_flag {
inline constexpr uint8_t Input = 1u << 0;
inline constexpr uint8_t Output = 1u << 1;
inline constexpr uint8_t Implicit = 1u << 2;   // not encoded and not shown in assembly
inline constexpr uint8_t Encoded = 1u << 3;    // IsBinaryMicrocodeRequired: false = shown but not encoded (VOP2 vcc)
inline constexpr uint8_t LaneMask = 1u << 4;   // FMT_NUM_M64: one bit per lane (wave32: 32 bits)
}  // namespace operand_flag

struct OperandSpec {
  FieldId field;        // None for implicit / display-only operands
  OperandTypeId type;
  uint8_t flags;        // operand_flag::*
  uint16_t size_bits;   // XML <OperandSize>
  uint16_t format;      // index into data_formats[]
};

struct InstEncoding {
  uint16_t instruction;  // index into instructions[]
  uint16_t encoding;     // index into encodings[]
  uint16_t opcode;
  uint16_t condition;    // absolute index into conditions[], or kConditionAlways
  uint32_t first_operand;
  uint8_t noperands;
};

// Predefined operand values (<OperandPredefinedValues>), compressed into runs sorted by value.
enum class ValueKind : uint8_t { Sgpr, Vgpr, Special, InlineInt, InlineFloat, LiteralMarker };
struct PredefRun {
  uint16_t value;   // first encoded value
  uint16_t count;   // > 1 only for Sgpr / Vgpr runs
  ValueKind kind;
  int32_t base;     // Sgpr/Vgpr: register of `value`; InlineInt: the integer; InlineFloat: IEEE f32 bits
  const char* name; // XML name of `value` (e.g. "s0", "VCC_LO", "0.5", "SRC_LITERAL")
};
struct OperandTypeInfo {
  const char* name;      // nullptr when the XML does not define the type
  uint16_t first_run, nruns;
  bool partitioned;      // IsPartitioned="true": the value is an immediate with its own sub-fields
};

struct Tables {
  const char* architecture;
  const char* source_file;
  const char* source_sha256;
  const char* copyright;
  const char* license;
  const char* sensitivity;
  const char* schema_version;
  const char* release_date;
  std::span<const Encoding> encodings;  // sorted by Order
  std::span<const uint32_t> identifiers;
  std::span<const Field> fields;
  std::span<const CondClause> clauses;
  std::span<const Condition> conditions;
  std::span<const InstructionInfo> instructions;
  std::span<const InstEncoding> inst_encodings;
  std::span<const OperandSpec> operands;
  std::span<const char* const> data_formats;
  std::span<const PredefRun> predefined;
  std::span<const OperandTypeInfo> operand_types;  // kOperandTypeCount entries, indexed by OperandTypeId
};

// The generated RDNA2 tables, or nullptr when the build had no AMD ISA XML (VI_GPU_XLAT_HAVE_ISA_TABLES=0).
const Tables* rdna2_tables();

// Field helpers. extract() reads the field from `words` (little-endian dwords of the instruction); the caller
// guarantees the encoding's dwords are present. find_field() returns nullptr when the encoding has no such field.
const Field* find_field(const Tables& t, const Encoding& e, FieldId id);
uint64_t extract(const Field& f, std::span<const uint32_t> words);
bool condition_holds(const Tables& t, const Encoding& e, uint16_t condition, std::span<const uint32_t> words);

// Lookup of an operand value in a type's predefined runs (nullptr if the value is not defined for the type).
const PredefRun* find_value(const Tables& t, OperandTypeId type, uint32_t value);

const char* family_name(Family f);

}  // namespace vi::gpu_xlat::isa
