// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "dxbcShaderConversion.h"
#include "log.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <map>
#include <set>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gits {
namespace DirectX {

namespace {

// Interface of the DXBC to DXIL converter of Windows (dxilconv.dll), which the Windows SDK has no
// header for
struct __declspec(uuid("5F956ED5-78D1-4B15-8247-F7187614A041")) IDxbcConverter : public IUnknown {
  // The container and the diagnostics are allocated with CoTaskMemAlloc
  virtual HRESULT STDMETHODCALLTYPE Convert(LPCVOID dxbc,
                                            UINT32 dxbcSize,
                                            LPCWSTR extraOptions,
                                            LPVOID* dxil,
                                            UINT32* dxilSize,
                                            LPWSTR* diagnostics) = 0;
  virtual HRESULT STDMETHODCALLTYPE ConvertInDriver(const UINT32* bytecode,
                                                    LPCVOID inputSignature,
                                                    UINT32 numInputSignatureElements,
                                                    LPCVOID outputSignature,
                                                    UINT32 numOutputSignatureElements,
                                                    LPCVOID patchConstantSignature,
                                                    UINT32 numPatchConstantSignatureElements,
                                                    LPCWSTR extraOptions,
                                                    IDxcBlob** dxilModule,
                                                    LPWSTR* diagnostics) = 0;
};
constexpr CLSID CLSID_DxbcConverter = {
    0x4900391e, 0xb752, 0x4edd, {0xa8, 0x85, 0x6f, 0xb7, 0x6e, 0x25, 0xad, 0xdb}};

HMODULE g_ConverterDll{};
DxcCreateInstanceProc g_CreateConverterInstance{};
bool g_ConverterInitialized{};

// DXIL operations
constexpr unsigned OpLoadInput = 4;
constexpr unsigned OpStoreOutput = 5;
constexpr unsigned OpCreateHandle = 57;
constexpr unsigned OpSample = 60;
constexpr unsigned OpSampleCmpLevelZero = 65;
constexpr unsigned OpTextureLoad = 66;
constexpr unsigned OpTextureGather = 73;
constexpr unsigned OpTextureGatherCmp = 74;
constexpr unsigned OpLoadPatchConstant = 104;
constexpr unsigned OpStorePatchConstant = 106;
constexpr unsigned OpOutputControlPointId = 107;
constexpr unsigned OpBitcastI32toF32 = 126;
constexpr unsigned OpBitcastF32toI32 = 127;

// Operands of the metadata the fixes refer to
constexpr std::string_view NullOperand = "null";
constexpr std::string_view HullShaderKind = "!\"hs\"";
constexpr std::string_view DomainShaderKind = "!\"ds\"";
constexpr std::string_view TessFactorSemantic = "i8 25";
constexpr std::string_view InsideTessFactorSemantic = "i8 26";
constexpr std::string_view HullShaderPropertiesTag = "i32 3";
constexpr std::string_view UndefinedInterpolation = "i8 0";

// Address space of thread group shared memory
constexpr std::string_view SharedMemoryPointer = " addrspace(3)*";

using Operands = std::vector<std::string>;

std::string_view Trim(std::string_view text) {
  const size_t first = text.find_first_not_of(" \t");
  if (first == std::string_view::npos) {
    return {};
  }
  return text.substr(first, text.find_last_not_of(" \t") - first + 1);
}

// Splits operands separated by commas that are not within brackets or quotes
Operands SplitOperands(std::string_view text) {
  Operands operands;
  if (Trim(text).empty()) {
    return operands;
  }
  int depth = 0;
  bool quoted = false;
  size_t start = 0;
  for (size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (c == '"') {
      quoted = !quoted;
    } else if (quoted) {
      continue;
    } else if (c == '(' || c == '[' || c == '{' || c == '<') {
      ++depth;
    } else if (c == ')' || c == ']' || c == '}' || c == '>') {
      --depth;
    } else if (c == ',' && depth == 0) {
      operands.emplace_back(Trim(text.substr(start, i - start)));
      start = i + 1;
    }
  }
  operands.emplace_back(Trim(text.substr(start)));
  return operands;
}

std::string JoinOperands(const Operands& operands) {
  std::string text;
  for (const std::string& operand : operands) {
    if (!text.empty()) {
      text += ", ";
    }
    text += operand;
  }
  return text;
}

// Gets the value of a constant operand, like 4 of "i32 4"
bool GetNumber(std::string_view operand, std::string_view type, long long& value) {
  if (!operand.starts_with(type) || operand.size() < type.size() + 2 ||
      operand[type.size()] != ' ') {
    return false;
  }
  const std::string_view digits = operand.substr(type.size() + 1);
  const auto result = std::from_chars(digits.data(), digits.data() + digits.size(), value);
  return result.ec == std::errc{} && result.ptr == digits.data() + digits.size();
}

std::string MakeNumber(std::string_view type, long long value) {
  return std::string(type) + " " + std::to_string(value);
}

// Finds the bracket closing the one at a position
size_t FindClosingBracket(std::string_view text, size_t open) {
  int depth = 0;
  for (size_t i = open; i < text.size(); ++i) {
    if (text[i] == '(') {
      ++depth;
    } else if (text[i] == ')' && --depth == 0) {
      return i;
    }
  }
  return std::string_view::npos;
}

// A call of a DXIL operation in a line of a function
struct DxilCall {
  unsigned OpCode{};
  Operands Arguments;
  // Range of the arguments in the line
  size_t Begin{};
  size_t End{};
};

bool ParseDxilCall(std::string_view line, DxilCall& call) {
  const size_t function = line.find(" @dx.op.");
  if (function == std::string_view::npos || line.starts_with("declare ")) {
    return false;
  }
  const size_t open = line.find('(', function);
  const size_t close =
      open != std::string_view::npos ? FindClosingBracket(line, open) : std::string_view::npos;
  if (close == std::string_view::npos) {
    return false;
  }
  call.Arguments = SplitOperands(line.substr(open + 1, close - open - 1));
  long long opCode{};
  if (call.Arguments.empty() || !GetNumber(call.Arguments[0], "i32", opCode)) {
    return false;
  }
  call.OpCode = static_cast<unsigned>(opCode);
  call.Begin = open + 1;
  call.End = close;
  return true;
}

std::string ReplaceArguments(std::string_view line, const DxilCall& call) {
  return std::string(line.substr(0, call.Begin)) + JoinOperands(call.Arguments) +
         std::string(line.substr(call.End));
}

// Name of the value an instruction defines, like %5 of "%5 = add i32 %4, 1"
std::string GetResultName(std::string_view line) {
  line = Trim(line);
  const size_t assignment = line.find(" = ");
  if (line.empty() || line.front() != '%' || assignment == std::string_view::npos) {
    return {};
  }
  return std::string(line.substr(0, assignment));
}

// Number of the offsets of a texture of a resource kind, the same as the validator expects
unsigned GetNumOffsets(long long resourceKind) {
  static constexpr unsigned numOffsets[] = {
      0, // Invalid
      1, // Texture1D
      2, // Texture2D
      2, // Texture2DMS
      3, // Texture3D
      0, // TextureCube
      1, // Texture1DArray
      2, // Texture2DArray
      2, // Texture2DMSArray
      0, // TextureCubeArray
  };
  return resourceKind >= 0 && resourceKind < static_cast<long long>(std::size(numOffsets))
             ? numOffsets[resourceKind]
             : 0;
}

// A module disassembled from the output of the converter, changed to what the DXIL validator
// accepts. The module is changed as text, as DXC has no passes for it.
class ConvertedModule {
public:
  explicit ConvertedModule(std::string_view text) {
    size_t position = 0;
    while (position < text.size()) {
      size_t end = text.find('\n', position);
      if (end == std::string_view::npos) {
        end = text.size();
      }
      std::string_view line = text.substr(position, end - position);
      if (!line.empty() && line.back() == '\r') {
        line.remove_suffix(1);
      }
      AddLine(std::string(line));
      position = end + 1;
    }
  }

  // Returns false with the error set if the module is of a kind that can't be fixed
  bool Fix(unsigned validatorMajor, unsigned validatorMinor, std::string& error) {
    SetTargetTriple();
    SetValidatorVersion(validatorMajor, validatorMinor);
    FixResources();
    MoveImmediateConstants();
    if (!SetEntryFunction(error) || !RetypeSharedMemory(error) || !MergeTessFactors(error)) {
      return false;
    }
    SetMaxTessFactor();
    SetInterpolationModes();
    RemoveExcessTextureOffsets();
    RemoveUnusedDeclarations();
    return true;
  }

  std::string GetText() const {
    std::string text;
    for (const std::string& line : m_Lines) {
      text += line;
      text += '\n';
    }
    return text;
  }

private:
  struct SharedMemory {
    long long Size{};
    size_t Line{};
    // Types the memory is accessed as
    std::set<std::string> AccessTypes;
    std::string ElementType;
  };

  void AddLine(std::string line) {
    constexpr std::string_view nodeStart = " = !{";
    const size_t assignment = line.find(nodeStart);
    if (!line.empty() && line.front() == '!' && line.back() == '}' &&
        assignment != std::string::npos) {
      const std::string id = line.substr(0, assignment);
      m_Nodes[id] = m_Lines.size();
      long long number{};
      const auto result = std::from_chars(id.data() + 1, id.data() + id.size(), number);
      if (result.ec == std::errc{} && result.ptr == id.data() + id.size()) {
        m_NextNode = std::max(m_NextNode, number + 1);
      }
    }
    m_Lines.push_back(std::move(line));
  }

  // Gets the operands of a metadata node, numbered or named
  bool GetNode(const std::string& id, Operands& operands) const {
    auto it = m_Nodes.find(id);
    if (it == m_Nodes.end()) {
      return false;
    }
    const std::string_view line = m_Lines[it->second];
    const size_t start = id.size() + 5;
    operands = SplitOperands(line.substr(start, line.size() - start - 1));
    return true;
  }

  void SetNode(const std::string& id, const Operands& operands) {
    m_Lines[m_Nodes.at(id)] = id + " = !{" + JoinOperands(operands) + "}";
  }

  std::string AddNode(const Operands& operands) {
    const std::string id = "!" + std::to_string(m_NextNode);
    AddLine(id + " = !{" + JoinOperands(operands) + "}");
    return id;
  }

  // Entry point: function, name, signatures, resources, properties
  bool GetEntryPoint(std::string& id, Operands& entryPoint) const {
    Operands entryPoints;
    if (!GetNode("!dx.entryPoints", entryPoints) || entryPoints.empty()) {
      return false;
    }
    id = entryPoints[0];
    return GetNode(id, entryPoint) && entryPoint.size() >= 5;
  }

  std::string GetShaderKind() const {
    Operands shaderModels;
    Operands shaderModel;
    if (!GetNode("!dx.shaderModel", shaderModels) || shaderModels.empty() ||
        !GetNode(shaderModels[0], shaderModel) || shaderModel.empty()) {
      return {};
    }
    return shaderModel[0];
  }

  bool HasLine(std::string_view prefix) const {
    for (const std::string& line : m_Lines) {
      if (line.starts_with(prefix)) {
        return true;
      }
    }
    return false;
  }

  // The converter does not set the target triple
  void SetTargetTriple() {
    if (!HasLine("target triple = ") && !m_Lines.empty()) {
      m_Lines[0] = "target triple = \"dxil-ms-dx\"\n" + m_Lines[0];
    }
  }

  // The converter makes the module for the first version of the validator, which DXC emits
  // metadata for that the validator in use does not take, like the type of SV_IsFrontFace
  void SetValidatorVersion(unsigned major, unsigned minor) {
    const std::string version = AddNode({MakeNumber("i32", major), MakeNumber("i32", minor)});
    constexpr const char* id = "!dx.valver";
    if (m_Nodes.count(id)) {
      SetNode(id, {version});
    } else {
      AddLine(std::string(id) + " = !{" + version + "}");
    }
  }

  // The converter declares a range of resources with the type of a single resource instead of
  // an array
  void FixResources() {
    Operands resources;
    Operands classes;
    if (!GetNode("!dx.resources", resources) || resources.empty() ||
        !GetNode(resources[0], classes)) {
      return;
    }
    // Shader resource views, unordered access views, constant buffers and samplers
    for (size_t resourceClass = 0; resourceClass < classes.size(); ++resourceClass) {
      Operands records;
      if (!GetNode(classes[resourceClass], records)) {
        continue;
      }
      for (const std::string& recordId : records) {
        // Id, global symbol, name, register space, first register, number of registers, kind
        Operands record;
        long long id{};
        long long count{};
        long long kind{};
        if (!GetNode(recordId, record) || record.size() < 7 || !GetNumber(record[0], "i32", id) ||
            !GetNumber(record[5], "i32", count)) {
          continue;
        }
        if (resourceClass < 2 && GetNumber(record[6], "i32", kind)) {
          m_ResourceKinds[{resourceClass, id}] = kind;
        }
        constexpr std::string_view symbolEnd = "* undef";
        std::string& symbol = record[1];
        if (count == 1 || !symbol.ends_with(symbolEnd) || symbol.front() == '[') {
          continue;
        }
        std::string type = symbol.substr(0, symbol.size() - symbolEnd.size());
        std::string addressSpace;
        const size_t addressSpaceStart = type.rfind(" addrspace(");
        if (addressSpaceStart != std::string::npos && type.back() == ')') {
          addressSpace = type.substr(addressSpaceStart);
          type.resize(addressSpaceStart);
        }
        // An unbounded range is an array of no elements
        symbol = "[" + std::to_string(count < 0 ? 0 : count) + " x " + type + "]" + addressSpace +
                 std::string(symbolEnd);
        SetNode(recordId, record);
      }
    }
  }

  // The converter puts the immediate constant buffer into an address space of its own, which
  // the validator does not take for a constant of the module
  void MoveImmediateConstants() {
    constexpr std::string_view addressSpace = " addrspace(5)";
    if (!HasLine("@dx.icb = ")) {
      return;
    }
    for (std::string& line : m_Lines) {
      for (size_t position = line.find(addressSpace); position != std::string::npos;
           position = line.find(addressSpace, position)) {
        line.erase(position, addressSpace.size());
      }
    }
  }

  // A hull shader without a control point phase passes its control points through. The
  // converter leaves it with no entry function, which the validator crashes on, so it gets one
  // that copies the control points.
  bool SetEntryFunction(std::string& error) {
    std::string id;
    Operands entryPoint;
    if (!GetEntryPoint(id, entryPoint)) {
      error = "DXBC shader converted to DXIL has no entry point";
      return false;
    }
    if (entryPoint[0] != NullOperand) {
      return true;
    }
    constexpr std::string_view name = "main";
    const std::string function = "@" + std::string(name) + "(";
    bool defined = false;
    for (const std::string& line : m_Lines) {
      defined |= line.find(function) != std::string::npos;
    }
    // Signatures of the input and of the output control points and of the patch constants
    Operands signatures;
    Operands inputs;
    Operands outputs;
    if (GetShaderKind() != HullShaderKind || defined || !GetNode(entryPoint[2], signatures) ||
        signatures.size() < 2 || !GetNode(signatures[0], inputs) ||
        !GetNode(signatures[1], outputs) || inputs.size() != outputs.size()) {
      error = "DXBC shader converted to DXIL has no entry function";
      return false;
    }

    const std::string controlPoint = "%controlPoint";
    std::string body = "define void " + function + ") {\n  " + controlPoint +
                       " = call i32 @dx.op.outputControlPointID.i32(i32 " +
                       std::to_string(OpOutputControlPointId) + ")\n";
    std::set<std::string> declarations{"declare i32 @dx.op.outputControlPointID.i32(i32)"};
    for (size_t i = 0; i < inputs.size(); ++i) {
      // Id, name, component type, semantic, semantic indices, interpolation, rows, columns
      Operands input;
      Operands output;
      long long inputId{};
      long long outputId{};
      long long rows{};
      long long columns{};
      // Type of the values and the name it has in the operations
      static const std::map<std::string_view, std::pair<const char*, const char*>> types{
          {"i8 2", {"i16", "i16"}}, {"i8 3", {"i16", "i16"}},  {"i8 4", {"i32", "i32"}},
          {"i8 5", {"i32", "i32"}}, {"i8 8", {"half", "f16"}}, {"i8 9", {"float", "f32"}}};
      if (!GetNode(inputs[i], input) || !GetNode(outputs[i], output) || input.size() < 8 ||
          output.size() < 8 || input[2] != output[2] || input[6] != output[6] ||
          input[7] != output[7] || !types.count(input[2]) || !GetNumber(input[0], "i32", inputId) ||
          !GetNumber(output[0], "i32", outputId) || !GetNumber(input[6], "i32", rows) ||
          !GetNumber(input[7], "i8", columns)) {
        error = "control points of the hull shader without a control point phase converted "
                "from DXBC are not supported";
        return false;
      }
      const std::string type = types.at(input[2]).first;
      const std::string overload = types.at(input[2]).second;
      for (long long row = 0; row < rows; ++row) {
        for (long long column = 0; column < columns; ++column) {
          const std::string location =
              ", i32 " + std::to_string(row) + ", i8 " + std::to_string(column) + ", ";
          const std::string value = "%value." + std::to_string(i) + "." + std::to_string(row) +
                                    "." + std::to_string(column);
          body += "  " + value + " = call " + type + " @dx.op.loadInput." + overload + "(i32 " +
                  std::to_string(OpLoadInput) + ", i32 " + std::to_string(inputId) + location +
                  "i32 " + controlPoint + ")\n  call void @dx.op.storeOutput." + overload +
                  "(i32 " + std::to_string(OpStoreOutput) + ", i32 " + std::to_string(outputId) +
                  location + type + " " + value + ")\n";
        }
      }
      declarations.insert("declare " + type + " @dx.op.loadInput." + overload +
                          "(i32, i32, i32, i8, i32)");
      declarations.insert("declare void @dx.op.storeOutput." + overload + "(i32, i32, i32, i8, " +
                          type + ")");
    }
    AddLine(body + "  ret void\n}");
    for (const std::string& declaration : declarations) {
      if (!HasLine(declaration)) {
        AddLine(declaration);
      }
    }
    entryPoint[0] = "void ()* @" + std::string(name);
    entryPoint[1] = "!\"" + std::string(name) + "\"";
    SetNode(id, entryPoint);
    return true;
  }

  // The converter leaves the interpolation mode of a signature element the shader does not
  // use undefined. The validator wants the elements packed into a row to have the same one,
  // which they have in DXBC.
  void SetInterpolationModes() {
    std::string id;
    Operands entryPoint;
    Operands signatures;
    if (!GetEntryPoint(id, entryPoint) || !GetNode(entryPoint[2], signatures)) {
      return;
    }
    for (const std::string& signature : signatures) {
      // Id, name, component type, semantic, semantic indices, interpolation, rows, columns,
      // first row
      struct Element {
        std::string Node;
        Operands Value;
        long long Rows{};
        long long FirstRow{};
      };
      std::vector<Element> elements;
      std::map<long long, std::string> modes;
      Operands elementIds;
      GetNode(signature, elementIds);
      for (const std::string& elementId : elementIds) {
        Element element{};
        element.Node = elementId;
        if (!GetNode(elementId, element.Value) || element.Value.size() < 9 ||
            !GetNumber(element.Value[6], "i32", element.Rows) ||
            !GetNumber(element.Value[8], "i32", element.FirstRow)) {
          continue;
        }
        if (element.Value[5] == UndefinedInterpolation) {
          elements.push_back(element);
          continue;
        }
        for (long long row = 0; row < element.Rows; ++row) {
          modes.emplace(element.FirstRow + row, element.Value[5]);
        }
      }
      for (Element& element : elements) {
        for (long long row = 0; row < element.Rows; ++row) {
          auto mode = modes.find(element.FirstRow + row);
          if (mode != modes.end()) {
            element.Value[5] = mode->second;
            SetNode(element.Node, element.Value);
            break;
          }
        }
      }
    }
  }

  // The converter leaves the maximum tessellation factor of a hull shader that does not declare
  // it zero, for which the validator wants the default of DXBC
  void SetMaxTessFactor() {
    std::string id;
    Operands entryPoint;
    Operands properties;
    if (GetShaderKind() != HullShaderKind || !GetEntryPoint(id, entryPoint) ||
        !GetNode(entryPoint[4], properties)) {
      return;
    }
    // Tags followed by their values
    for (size_t i = 0; i + 1 < properties.size(); i += 2) {
      // Patch constant function, numbers of control points, domain, partitioning, output
      // primitive, maximum tessellation factor
      Operands hullShader;
      if (properties[i] == HullShaderPropertiesTag && GetNode(properties[i + 1], hullShader) &&
          hullShader.size() >= 7 && hullShader[6] == "float 0.000000e+00") {
        hullShader[6] = "float 6.400000e+01";
        SetNode(properties[i + 1], hullShader);
      }
    }
  }

  // The converter makes elements of the patch constant signature of the tessellation factors
  // the way they are accessed, each on its own if not indexed. In DXIL the tessellation factors
  // of an edge kind are the rows of a single element.
  bool MergeTessFactors(std::string& error) {
    const std::string kind = GetShaderKind();
    std::string id;
    Operands entryPoint;
    Operands signatures;
    Operands elementIds;
    if ((kind != HullShaderKind && kind != DomainShaderKind) || !GetEntryPoint(id, entryPoint) ||
        !GetNode(entryPoint[2], signatures) || signatures.size() < 3 ||
        !GetNode(signatures[2], elementIds)) {
      return true;
    }
    // Id, name, component type, semantic, semantic indices, interpolation, rows, columns, first
    // row, first column
    constexpr size_t numElementOperands = 10;
    struct Element {
      std::string Node;
      Operands Value;
      Operands Indices;
      long long Rows{};
      long long FirstRow{};
      bool Merged{};
    };
    // Element and row the first row of an element becomes, by the id of the element
    struct Target {
      long long Element{};
      long long Row{};
    };
    std::vector<Element> elements;
    std::map<long long, Target> targets;
    // Elements the tessellation factors are merged into, by semantic
    std::map<std::string, size_t> factors;
    bool changed = false;
    for (const std::string& elementId : elementIds) {
      Element element{};
      element.Node = elementId;
      long long number{};
      if (!GetNode(elementId, element.Value) || element.Value.size() < numElementOperands ||
          !GetNumber(element.Value[0], "i32", number) ||
          !GetNumber(element.Value[6], "i32", element.Rows) ||
          !GetNumber(element.Value[8], "i32", element.FirstRow) ||
          !GetNode(element.Value[4], element.Indices)) {
        return true;
      }
      const std::string& semantic = element.Value[3];
      const bool factor = semantic == TessFactorSemantic || semantic == InsideTessFactorSemantic;
      auto it = factor ? factors.find(semantic) : factors.end();
      if (it != factors.end()) {
        Element& first = elements[it->second];
        bool same = element.FirstRow == first.FirstRow + first.Rows;
        // Name, component type, interpolation, columns and first column
        for (size_t operand : {1, 2, 5, 7, 9}) {
          same &= element.Value[operand] == first.Value[operand];
        }
        if (same) {
          targets[number] = {static_cast<long long>(it->second), first.Rows};
          first.Rows += element.Rows;
          first.Indices.insert(first.Indices.end(), element.Indices.begin(), element.Indices.end());
          first.Merged = true;
          changed = true;
          continue;
        }
      } else if (factor) {
        factors[semantic] = elements.size();
      }
      changed |= number != static_cast<long long>(elements.size());
      targets[number] = {static_cast<long long>(elements.size()), 0};
      elements.push_back(std::move(element));
    }
    if (!changed) {
      return true;
    }
    elementIds.clear();
    for (size_t i = 0; i < elements.size(); ++i) {
      Element& element = elements[i];
      element.Value[0] = MakeNumber("i32", static_cast<long long>(i));
      if (element.Merged) {
        element.Value[4] = AddNode(element.Indices);
        element.Value[6] = MakeNumber("i32", element.Rows);
      }
      SetNode(element.Node, element.Value);
      elementIds.push_back(element.Node);
    }
    SetNode(signatures[2], elementIds);

    unsigned rows = 0;
    for (std::string& line : m_Lines) {
      // Operation, element, row, column
      DxilCall call;
      long long element{};
      long long row{};
      if (!ParseDxilCall(line, call) ||
          (call.OpCode != OpLoadPatchConstant && call.OpCode != OpStorePatchConstant) ||
          call.Arguments.size() < 4) {
        continue;
      }
      auto it =
          GetNumber(call.Arguments[1], "i32", element) ? targets.find(element) : targets.end();
      if (it == targets.end()) {
        error = "access of a patch constant of the DXBC shader converted to DXIL is not supported";
        return false;
      }
      call.Arguments[1] = MakeNumber("i32", it->second.Element);
      std::string index;
      if (it->second.Row && GetNumber(call.Arguments[2], "i32", row)) {
        call.Arguments[2] = MakeNumber("i32", row + it->second.Row);
      } else if (it->second.Row) {
        const std::string value = "%patchConstantRow." + std::to_string(rows++);
        index = "  " + value + " = add " + call.Arguments[2] + ", " +
                std::to_string(it->second.Row) + "\n";
        call.Arguments[2] = "i32 " + value;
      }
      line = index + ReplaceArguments(line, call);
    }
    return true;
  }

  // The converter leaves declarations of functions that are not used, which the validator
  // rejects. The entry function of a hull shader without a control point phase is used only by
  // the metadata.
  void RemoveUnusedDeclarations() {
    constexpr std::string_view declaration = "declare ";
    auto isNameCharacter = [](char c) {
      return std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '_' || c == '$' ||
             c == '-';
    };
    std::set<std::string_view> used;
    for (const std::string& line : m_Lines) {
      if (line.starts_with(declaration)) {
        continue;
      }
      const std::string_view text = line;
      for (size_t start = text.find('@'); start != std::string_view::npos;
           start = text.find('@', start + 1)) {
        size_t end = start + 1;
        while (end < text.size() && isNameCharacter(text[end])) {
          ++end;
        }
        used.insert(text.substr(start, end - start));
      }
    }
    for (std::string& line : m_Lines) {
      const size_t name = line.starts_with(declaration) ? line.find(" @") : std::string::npos;
      const size_t nameEnd = name != std::string::npos ? line.find('(', name) : std::string::npos;
      if (nameEnd != std::string::npos &&
          !used.count(std::string_view(line).substr(name + 1, nameEnd - name - 1))) {
        line.clear();
      }
    }
  }

  // The converter gives offsets to textures that have none, like cube textures, or more of
  // them than the texture has dimensions
  void RemoveExcessTextureOffsets() {
    // Resource class and id of the resource handles of a function
    std::unordered_map<std::string, std::pair<size_t, long long>> handles;
    for (std::string& line : m_Lines) {
      if (line.starts_with("define ")) {
        handles.clear();
        continue;
      }
      DxilCall call;
      if (!ParseDxilCall(line, call)) {
        continue;
      }
      if (call.OpCode == OpCreateHandle) {
        // Operation, resource class, id, index
        long long resourceClass{};
        long long id{};
        if (call.Arguments.size() >= 3 && GetNumber(call.Arguments[1], "i8", resourceClass) &&
            GetNumber(call.Arguments[2], "i32", id)) {
          handles[GetResultName(line)] = {static_cast<size_t>(resourceClass), id};
        }
        continue;
      }
      // Position of the first offset and the number of offsets among the arguments
      size_t firstOffset{};
      size_t numOffsets{};
      if (call.OpCode >= OpSample && call.OpCode <= OpSampleCmpLevelZero) {
        firstOffset = 7;
        numOffsets = 3;
      } else if (call.OpCode == OpTextureLoad) {
        firstOffset = 6;
        numOffsets = 3;
      } else if (call.OpCode == OpTextureGather || call.OpCode == OpTextureGatherCmp) {
        firstOffset = 7;
        numOffsets = 2;
      } else {
        continue;
      }
      constexpr std::string_view handleType = "%dx.types.Handle ";
      if (call.Arguments.size() < firstOffset + numOffsets ||
          !call.Arguments[1].starts_with(handleType)) {
        continue;
      }
      auto handle = handles.find(call.Arguments[1].substr(handleType.size()));
      auto kind =
          handle != handles.end() ? m_ResourceKinds.find(handle->second) : m_ResourceKinds.end();
      if (kind == m_ResourceKinds.end()) {
        continue;
      }
      bool changed = false;
      for (size_t i = GetNumOffsets(kind->second); i < numOffsets; ++i) {
        std::string& offset = call.Arguments[firstOffset + i];
        if (offset != "i32 undef") {
          offset = "i32 undef";
          changed = true;
        }
      }
      if (changed) {
        line = ReplaceArguments(line, call);
      }
    }
  }

  // The converter makes thread group shared memory an array of bytes and accesses it through
  // pointers cast to the type of the access, which the validator rejects. The memory becomes an
  // array of the 32 bit values it is accessed as.
  bool RetypeSharedMemory(std::string& error) {
    constexpr std::string_view globalStart = " = internal addrspace(3) global [";
    constexpr std::string_view globalEnd = " x i8] undef, align 4";
    constexpr std::string_view notSupported =
        "access of thread group shared memory of the DXBC shader converted to DXIL is not "
        "supported";
    std::map<std::string, SharedMemory> memories;
    for (size_t i = 0; i < m_Lines.size(); ++i) {
      const std::string& line = m_Lines[i];
      const size_t start = line.find(globalStart);
      if (line.empty() || line.front() != '@' || start == std::string::npos ||
          !line.ends_with(globalEnd)) {
        continue;
      }
      SharedMemory memory{};
      memory.Line = i;
      const char* size = line.data() + start + globalStart.size();
      const char* sizeEnd = line.data() + line.size() - globalEnd.size();
      const auto result = std::from_chars(size, sizeEnd, memory.Size);
      if (result.ec != std::errc{} || result.ptr != sizeEnd || memory.Size % 4) {
        error = notSupported;
        return false;
      }
      memories[line.substr(0, start)] = memory;
    }
    if (memories.empty()) {
      return true;
    }

    // An access is a pointer to a byte of the memory cast to a pointer to the accessed type,
    // either a pair of instructions or a constant within an instruction
    struct Access {
      size_t Line{};
      std::string Memory;
      std::string Type;
      // Offset in bytes, a value for the instructions
      std::string Index;
      // Range of the constant in the line
      size_t Begin{};
      size_t End{};
      bool Constant{};
    };
    // Parses the pointer to a byte: type, pointer to the memory, indices of the array and of
    // the byte. Returns false if it is not a pointer to shared memory.
    auto parsePointer = [&memories](std::string_view text, Access& access) {
      const Operands operands = SplitOperands(text);
      const size_t global = operands.size() == 4 ? operands[1].rfind("* @") : std::string::npos;
      if (global == std::string::npos || !memories.count(operands[1].substr(global + 2))) {
        return false;
      }
      access.Memory = operands[1].substr(global + 2);
      access.Index = operands[2] == "i32 0" ? operands[3] : "";
      return true;
    };
    std::vector<Access> accesses;
    for (size_t i = 0; i < m_Lines.size(); ++i) {
      const std::string_view line = m_Lines[i];
      if (line.starts_with("@llvm.used = ")) {
        // Keeps the memory in the module, as an array of pointers to bytes
        m_Lines[i].clear();
        continue;
      }
      constexpr std::string_view inbounds = "inbounds ";
      constexpr std::string_view instruction = " = getelementptr ";
      const size_t start = line.find(instruction);
      Access access{};
      access.Line = i;
      if (Trim(line).starts_with("%") && start != std::string_view::npos) {
        std::string_view text = line.substr(start + instruction.size());
        if (text.starts_with(inbounds)) {
          text.remove_prefix(inbounds.size());
        }
        if (!parsePointer(text, access)) {
          continue;
        }
        const std::string_view next = i + 1 < m_Lines.size() ? Trim(m_Lines[i + 1]) : "";
        const std::string cast = GetResultName(next) + " = bitcast i8" +
                                 std::string(SharedMemoryPointer) + " " + GetResultName(line) +
                                 " to ";
        if (!next.starts_with(cast) || !next.ends_with(SharedMemoryPointer)) {
          error = notSupported;
          return false;
        }
        access.Type =
            next.substr(cast.size(), next.size() - cast.size() - SharedMemoryPointer.size());
        accesses.push_back(access);
        continue;
      }
      constexpr std::string_view cast = "bitcast (";
      const std::string constant =
          std::string(cast) + "i8" + std::string(SharedMemoryPointer) + " getelementptr ";
      for (size_t begin = line.find(constant); begin != std::string_view::npos;
           begin = line.find(constant, begin + 1)) {
        const size_t end = FindClosingBracket(line, begin + cast.size() - 1);
        const size_t open = line.find('(', begin + constant.size());
        const size_t close = open != std::string_view::npos ? FindClosingBracket(line, open) : open;
        constexpr std::string_view to = " to ";
        if (end == std::string_view::npos || close == std::string_view::npos || close > end) {
          error = notSupported;
          return false;
        }
        if (!parsePointer(line.substr(open + 1, close - open - 1), access)) {
          continue;
        }
        const std::string_view type = line.substr(close + 1, end - close - 1);
        if (!type.starts_with(to) || !type.ends_with(SharedMemoryPointer)) {
          error = notSupported;
          return false;
        }
        access.Type = type.substr(to.size(), type.size() - to.size() - SharedMemoryPointer.size());
        access.Begin = begin;
        access.End = end + 1;
        access.Constant = true;
        accesses.push_back(access);
      }
    }

    for (const Access& access : accesses) {
      long long index{};
      if ((access.Type != "float" && access.Type != "i32") || !access.Index.starts_with("i32 ") ||
          (access.Constant && (!GetNumber(access.Index, "i32", index) || index % 4))) {
        error = notSupported;
        return false;
      }
      memories[access.Memory].AccessTypes.insert(access.Type);
    }
    for (auto& [name, memory] : memories) {
      memory.ElementType = memory.AccessTypes.size() == 1 ? *memory.AccessTypes.begin() : "i32";
      m_Lines[memory.Line] = name + std::string(globalStart) + std::to_string(memory.Size / 4) +
                             " x " + memory.ElementType + "] undef, align 4";
    }

    // Pointers and lines of the accesses of a type other than the one of the elements of the
    // memory
    std::set<std::string> castPointers;
    std::set<size_t> castLines;
    // The constants of a line are replaced starting with the last one
    for (auto it = accesses.rbegin(); it != accesses.rend(); ++it) {
      const Access& access = *it;
      const SharedMemory& memory = memories[access.Memory];
      const std::string array =
          "[" + std::to_string(memory.Size / 4) + " x " + memory.ElementType + "]";
      const std::string pointer = array + ", " + array + std::string(SharedMemoryPointer) + " " +
                                  access.Memory + ", i32 0, i32 ";
      // The accesses are at offsets in bytes
      if (access.Constant) {
        long long index{};
        GetNumber(access.Index, "i32", index);
        m_Lines[access.Line].replace(access.Begin, access.End - access.Begin,
                                     "getelementptr inbounds (" + pointer +
                                         std::to_string(index / 4) + ")");
        if (access.Type != memory.ElementType) {
          castLines.insert(access.Line);
        }
      } else {
        const std::string index = GetResultName(m_Lines[access.Line]);
        const std::string result = GetResultName(m_Lines[access.Line + 1]);
        m_Lines[access.Line] = "  " + index + " = lshr " + access.Index + ", 2";
        m_Lines[access.Line + 1] = "  " + result + " = getelementptr " + pointer + index;
        if (access.Type != memory.ElementType) {
          castPointers.insert(result);
        }
      }
    }
    if (castPointers.empty() && castLines.empty()) {
      return true;
    }

    // Floats are loaded from and stored to memory of integers
    constexpr std::string_view floatPointer = "float addrspace(3)* ";
    constexpr std::string_view intPointer = "i32 addrspace(3)* ";
    constexpr std::string_view load = " = load float, ";
    constexpr std::string_view store = "store float ";
    unsigned stored = 0;
    for (size_t i = 0; i < m_Lines.size(); ++i) {
      std::string& line = m_Lines[i];
      const size_t pointer = line.find(floatPointer);
      const size_t alignment = line.rfind(", align ");
      const bool access =
          pointer != std::string::npos && alignment != std::string::npos && alignment > pointer;
      const std::string address = access ? line.substr(pointer + floatPointer.size(),
                                                       alignment - pointer - floatPointer.size())
                                         : "";
      if (!castLines.count(i) && !castPointers.count(address)) {
        continue;
      }
      const std::string_view text = Trim(line);
      const std::string result = GetResultName(text);
      const std::string rest = access ? line.substr(alignment) : "";
      if (access && !result.empty() && text.substr(result.size()).starts_with(load)) {
        const std::string value = "%shared." + result.substr(1);
        line = "  " + value + " = load i32, " + std::string(intPointer) + address + rest + "\n  " +
               result + " = call float @dx.op.bitcastI32toF32(i32 " +
               std::to_string(OpBitcastI32toF32) + ", i32 " + value + ")";
      } else if (access && text.starts_with(store) && pointer >= 2) {
        const size_t valueStart = line.find(store) + store.size();
        const std::string value = "%shared.store." + std::to_string(stored++);
        line = "  " + value + " = call i32 @dx.op.bitcastF32toI32(i32 " +
               std::to_string(OpBitcastF32toI32) + ", float " +
               line.substr(valueStart, pointer - 2 - valueStart) + ")\n  store i32 " + value +
               ", " + std::string(intPointer) + address + rest;
      } else {
        error = notSupported;
        return false;
      }
    }
    for (const char* declaration : {"declare float @dx.op.bitcastI32toF32(i32, i32)",
                                    "declare i32 @dx.op.bitcastF32toI32(i32, float)"}) {
      if (!HasLine(declaration)) {
        AddLine(declaration);
      }
    }
    return true;
  }

private:
  std::vector<std::string> m_Lines;
  // Lines of the metadata nodes by their ids
  std::unordered_map<std::string, size_t> m_Nodes;
  long long m_NextNode{};
  // Kinds of the shader resource views and the unordered access views, by resource class and id
  std::map<std::pair<size_t, long long>, long long> m_ResourceKinds;
};

DxcCreateInstanceProc GetConverterFactory() {
  if (!g_ConverterInitialized) {
    g_ConverterInitialized = true;
    // The converter is a part of Windows, one next to the executable takes precedence
    g_ConverterDll =
        LoadLibraryExW(L"dxilconv.dll", nullptr,
                       LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (g_ConverterDll) {
      g_CreateConverterInstance = reinterpret_cast<DxcCreateInstanceProc>(
          GetProcAddress(g_ConverterDll, "DxcCreateInstance"));
    }
    if (!g_CreateConverterInstance) {
      LOG_ERROR << "ShaderInstrumentation: DXBC to DXIL converter (dxilconv.dll) is not "
                   "available, DXBC shaders can't be instrumented";
    }
  }
  return g_CreateConverterInstance;
}

std::string GetErrors(IDxcOperationResult* result) {
  Microsoft::WRL::ComPtr<IDxcBlobEncoding> errors;
  if (!result || FAILED(result->GetErrorBuffer(&errors)) || !errors) {
    return {};
  }
  std::string text(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize());
  for (char& c : text) {
    if (c == '\n' || c == '\r' || c == '\0') {
      c = ' ';
    }
  }
  return text;
}

} // namespace

bool ConvertDxbcShaderToDxil(const DxbcShaderConversionTools& tools,
                             const D3D12_SHADER_BYTECODE& bytecode,
                             Microsoft::WRL::ComPtr<IDxcBlob>& container,
                             std::string& error) {
  DxcCreateInstanceProc createInstance = GetConverterFactory();
  if (!createInstance) {
    error = "DXBC to DXIL converter (dxilconv.dll) is not available";
    return false;
  }
  // A converter keeps the module it creates, so it is not shared between shaders
  Microsoft::WRL::ComPtr<IDxbcConverter> converter;
  if (FAILED(createInstance(CLSID_DxbcConverter, IID_PPV_ARGS(&converter))) || !converter) {
    error = "creation of the DXBC to DXIL converter failed";
    return false;
  }
  void* dxil{};
  UINT32 dxilSize{};
  LPWSTR diagnostics{};
  HRESULT hr =
      converter->Convert(bytecode.pShaderBytecode, static_cast<UINT32>(bytecode.BytecodeLength),
                         nullptr, &dxil, &dxilSize, &diagnostics);
  std::string messages;
  if (diagnostics) {
    // Diagnostics of the converter are ASCII
    for (const wchar_t* c = diagnostics; *c; ++c) {
      messages += *c == L'\n' || *c == L'\r' ? ' ' : static_cast<char>(*c);
    }
    CoTaskMemFree(diagnostics);
  }
  Microsoft::WRL::ComPtr<IDxcBlobEncoding> converted;
  if (SUCCEEDED(hr) && dxil && dxilSize) {
    hr = tools.Utils->CreateBlob(dxil, dxilSize, DXC_CP_ACP, &converted);
  } else if (SUCCEEDED(hr)) {
    hr = E_FAIL;
  }
  CoTaskMemFree(dxil);
  if (FAILED(hr) || !converted) {
    error = "conversion of the DXBC shader to DXIL failed " + messages;
    return false;
  }

  DxcBuffer buffer{};
  buffer.Ptr = converted->GetBufferPointer();
  buffer.Size = converted->GetBufferSize();
  buffer.Encoding = 0;
  Microsoft::WRL::ComPtr<IDxcResult> disassembleResult;
  Microsoft::WRL::ComPtr<IDxcBlobUtf8> disassembly;
  HRESULT status = E_FAIL;
  if (FAILED(tools.Compiler->Disassemble(&buffer, IID_PPV_ARGS(&disassembleResult))) ||
      !disassembleResult || FAILED(disassembleResult->GetStatus(&status)) || FAILED(status) ||
      FAILED(
          disassembleResult->GetOutput(DXC_OUT_DISASSEMBLY, IID_PPV_ARGS(&disassembly), nullptr)) ||
      !disassembly || !disassembly->GetStringLength()) {
    error = "disassembling of the DXBC shader converted to DXIL failed";
    return false;
  }

  Microsoft::WRL::ComPtr<IDxcVersionInfo> validatorVersion;
  UINT32 validatorMajor{};
  UINT32 validatorMinor{};
  if (FAILED(tools.Validator->QueryInterface(IID_PPV_ARGS(&validatorVersion))) ||
      FAILED(validatorVersion->GetVersion(&validatorMajor, &validatorMinor))) {
    error = "version of the DXIL validator is not available";
    return false;
  }
  ConvertedModule module(
      std::string_view(disassembly->GetStringPointer(), disassembly->GetStringLength()));
  if (!module.Fix(validatorMajor, validatorMinor, error)) {
    return false;
  }
  const std::string text = module.GetText();

  Microsoft::WRL::ComPtr<IDxcBlobEncoding> source;
  Microsoft::WRL::ComPtr<IDxcOperationResult> assembleResult;
  status = E_FAIL;
  if (FAILED(tools.Utils->CreateBlob(text.data(), static_cast<UINT32>(text.size()), DXC_CP_UTF8,
                                     &source)) ||
      FAILED(tools.Assembler->AssembleToContainer(source.Get(), &assembleResult)) ||
      !assembleResult || FAILED(assembleResult->GetStatus(&status)) || FAILED(status) ||
      FAILED(assembleResult->GetResult(&container)) || !container) {
    container.Reset();
    error =
        "assembling of the DXBC shader converted to DXIL failed " + GetErrors(assembleResult.Get());
    return false;
  }
  return true;
}

void ReleaseDxbcShaderConverter() {
  g_CreateConverterInstance = nullptr;
  if (g_ConverterDll) {
    FreeLibrary(g_ConverterDll);
    g_ConverterDll = nullptr;
  }
  g_ConverterInitialized = false;
}

} // namespace DirectX
} // namespace gits
