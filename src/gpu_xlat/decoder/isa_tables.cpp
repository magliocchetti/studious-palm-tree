// RDNA2 ISA tables: the build-time generated rdna2_isa_tables.inc (tools/gen_rdna2_tables.py) plus the small
// helpers every table consumer shares (field extraction, encoding conditions, predefined operand values).
#include <algorithm>
#include <iterator>

#include "vi/gpu_xlat/isa.h"

#if VI_GPU_XLAT_HAVE_ISA_TABLES
#include "rdna2_isa_tables.inc"
#endif

namespace vi::gpu_xlat::isa {

const Tables* rdna2_tables() {
#if VI_GPU_XLAT_HAVE_ISA_TABLES
  return &generated::kTables;
#else
  return nullptr;
#endif
}

const Field* find_field(const Tables& t, const Encoding& e, FieldId id) {
  const size_t first = e.first_field;
  const size_t end = first + e.nfields;
  if (end > t.fields.size()) return nullptr;
  for (size_t i = first; i < end; ++i) {
    if (t.fields[i].id == id) return &t.fields[i];
  }
  return nullptr;
}

uint64_t extract(const Field& f, std::span<const uint32_t> words) {
  uint64_t value = 0;
  unsigned shift = 0;
  for (unsigned r = 0; r < f.nranges && r < 2; ++r) {
    const unsigned off = f.ranges[r].offset;
    const unsigned cnt = f.ranges[r].count;
    uint64_t part = 0;
    // A range may straddle a dword boundary: read it bit-group by bit-group from the dwords it touches.
    for (unsigned got = 0; got < cnt;) {
      const unsigned bit = off + got;
      const size_t dw = bit / 32;
      const unsigned in_dw = bit % 32;
      const unsigned take = std::min(cnt - got, 32 - in_dw);
      const uint64_t word = dw < words.size() ? words[dw] : 0;
      const uint64_t chunk = (word >> in_dw) & ((uint64_t{1} << take) - 1);
      part |= chunk << got;
      got += take;
    }
    value |= part << shift;
    shift += cnt;
  }
  return (value << f.pad_bits) | f.pad_value;
}

bool condition_holds(const Tables& t, const Encoding& e, uint16_t condition, std::span<const uint32_t> words) {
  if (condition == kConditionAlways) return true;
  if (condition >= t.conditions.size()) return false;
  const Condition& c = t.conditions[condition];
  for (size_t i = 0; i < c.nclauses; ++i) {
    const size_t ci = size_t{c.first_clause} + i;
    if (ci >= t.clauses.size()) return false;
    const CondClause& cl = t.clauses[ci];
    const Field* f = find_field(t, e, cl.field);
    if (f == nullptr) return false;
    const uint64_t v = extract(*f, words);
    bool in = false;
    for (size_t k = 0; k < cl.nvalues && k < std::size(cl.values); ++k) in = in || v == cl.values[k];
    bool ok = false;
    switch (cl.op) {
      case CondOp::Eq: ok = cl.nvalues == 1 && v == cl.values[0]; break;
      case CondOp::Ne: ok = cl.nvalues == 1 && v != cl.values[0]; break;
      case CondOp::In: ok = in; break;
      case CondOp::NotIn: ok = !in; break;
    }
    if (!ok) return false;
  }
  return true;
}

const PredefRun* find_value(const Tables& t, OperandTypeId type, uint32_t value) {
  const size_t ti = static_cast<size_t>(type);
  if (ti >= t.operand_types.size()) return nullptr;
  const OperandTypeInfo& info = t.operand_types[ti];
  const size_t first = info.first_run;
  const size_t end = first + info.nruns;
  if (info.name == nullptr || end > t.predefined.size()) return nullptr;
  // Runs are sorted by value and never overlap: the candidate is the last run starting at or below `value`.
  const auto begin_it = t.predefined.begin() + static_cast<std::ptrdiff_t>(first);
  const auto end_it = t.predefined.begin() + static_cast<std::ptrdiff_t>(end);
  auto it = std::upper_bound(begin_it, end_it, value,
                             [](uint32_t v, const PredefRun& r) { return v < r.value; });
  if (it == begin_it) return nullptr;
  --it;
  if (value >= uint32_t{it->value} + it->count) return nullptr;
  return &*it;
}

const char* family_name(Family f) {
  switch (f) {
    case Family::SOP1: return "SOP1";
    case Family::SOPC: return "SOPC";
    case Family::SOPP: return "SOPP";
    case Family::SOPK: return "SOPK";
    case Family::SOP2: return "SOP2";
    case Family::SMEM: return "SMEM";
    case Family::VOP1: return "VOP1";
    case Family::VOPC: return "VOPC";
    case Family::VOP2: return "VOP2";
    case Family::VINTRP: return "VINTRP";
    case Family::VOP3: return "VOP3";
    case Family::VOP3P: return "VOP3P";
    case Family::DS: return "DS";
    case Family::MUBUF: return "MUBUF";
    case Family::MTBUF: return "MTBUF";
    case Family::MIMG: return "MIMG";
    case Family::EXP: return "EXP";
    case Family::FLAT: return "FLAT";
    case Family::GLOBAL: return "GLOBAL";
    case Family::SCRATCH: return "SCRATCH";
  }
  return "?";
}

}  // namespace vi::gpu_xlat::isa
