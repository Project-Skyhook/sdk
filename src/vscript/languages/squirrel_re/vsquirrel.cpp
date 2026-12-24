//===============================================================================//
//
// Purpose: VSquirrel VM
//
//===============================================================================//
#include "tier0/fasttimer.h"
#include "tier0/commandline.h"
#include "vscript/vscript.h"
#include "pluginsystem/modsystem.h"
#include "sqclosure.h"
#include "sqfuncproto.h"
#include "sqstring.h"
#include "sqtable.h"
#include "sqclass.h"
#include "vsquirrel.h"
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>
#include "rapidjson/prettywriter.h"
#include "rapidjson/stringbuffer.h"

//---------------------------------------------------------------------------------
// Console variables
//---------------------------------------------------------------------------------
static ConVar script_profile_codecalls("script_profile_codecalls", "0", FCVAR_DEVELOPMENTONLY, "Prints duration of native calls to script functions.", "0 = none, 1 = slow calls, 2 = all ( !slower! )");
static ConVar script_show_output("script_show_output", "0", FCVAR_RELEASE, "Prints the VM output to the console ( !slower! ).", true, 0.f, true, 2.f, "0 = log to file. 1 = 0 + log to console. 2 = 1 + log to notify");
static ConVar script_show_warning("script_show_warning", "0", FCVAR_RELEASE, "Prints the VM warning output to the console ( !slower! ).", true, 0.f, true, 2.f, "0 = log to file. 1 = 0 + log to console. 2 = 1 + log to notify");

// Callbacks for registering abstracted script functions.
void(*ServerScriptRegister_Callback)(CSquirrelVM* const s) = nullptr;
void(*ClientScriptRegister_Callback)(CSquirrelVM* const s) = nullptr;
void(*UiScriptRegister_Callback)(CSquirrelVM* const s) = nullptr;

// Callbacks for registering script enums.
void(*ServerScriptRegisterEnum_Callback)(CSquirrelVM* const s) = nullptr;
void(*ClientScriptRegisterEnum_Callback)(CSquirrelVM* const s) = nullptr;
void(*UIScriptRegisterEnum_Callback)(CSquirrelVM* const s) = nullptr;

// Admin panel functions, NULL on dedicated and client only builds.
void(*UiServerScriptRegister_Callback)(CSquirrelVM* const s) = nullptr;
void(*UiAdminPanelScriptRegister_Callback)(CSquirrelVM* const s) = nullptr;

// Registering constants in scripts.
void(*ScriptConstantRegister_Callback)(CSquirrelVM* const s) = nullptr;

static void Script_ResetApiDumpForContext(SQCONTEXT context);

//---------------------------------------------------------------------------------
// Purpose: Initialises a Squirrel VM instance
// Output : True on success, false on failure
//---------------------------------------------------------------------------------
bool CSquirrelVM::Init(CSquirrelVM* s, SQCONTEXT context, SQFloat curTime)
{
	Script_ResetApiDumpForContext(context);

	// original func always returns true, added check just in case.
	if (!CSquirrelVM__Init(s, context, curTime))
	{
		return false;
	}

	Msg((eDLL_T)context, "Created %s VM: '0x%p'\n", s->GetVM()->_sharedstate->_contextname, s);

	switch (context)
	{
	case SQCONTEXT::SERVER:
		g_pServerScript = s;

		if (ServerScriptRegister_Callback)
			ServerScriptRegister_Callback(s);

		break;
	case SQCONTEXT::CLIENT:
		g_pClientScript = s;

		if (ClientScriptRegister_Callback)
			ClientScriptRegister_Callback(s);

		break;
	case SQCONTEXT::UI:
		g_pUIScript = s;

		if (UiScriptRegister_Callback)
			UiScriptRegister_Callback(s);

		if (UiServerScriptRegister_Callback)
			UiServerScriptRegister_Callback(s);

		if (UiAdminPanelScriptRegister_Callback)
			UiAdminPanelScriptRegister_Callback(s);

		break;
	}

	return true;
}

//---------------------------------------------------------------------------------
// Purpose: destroys the signal entry list head
// Input  : *s - 
//			v - 
//			f - 
// Output : true on success, false otherwise
//---------------------------------------------------------------------------------
bool CSquirrelVM::DestroySignalEntryListHead(CSquirrelVM* s, HSQUIRRELVM v, SQFloat f)
{
	SQBool result = CSquirrelVM__DestroySignalEntryListHead(s, v, f);
	s->RegisterConstant("DEVELOPER", developer->GetInt());

	// Must have one.
	Assert(ScriptConstantRegister_Callback);
	ScriptConstantRegister_Callback(s);

	return result;
}

//---------------------------------------------------------------------------------
// Purpose: registers a global constant
// Input  : *name - 
//			value - 
//---------------------------------------------------------------------------------
SQRESULT CSquirrelVM::RegisterConstant(const SQChar* name, SQInteger value)
{
	return CSquirrelVM__RegisterConstant(this, name, value);
}

//---------------------------------------------------------------------------------
// Purpose: runs text as script on the VM
// Input  : *script - 
// Output : true on success, false otherwise
//---------------------------------------------------------------------------------
bool CSquirrelVM::Run(const SQChar* const script)
{
	Assert(m_hVM);

	bool success = false;
	SQBufState bufState(script);

	if (SQ_SUCCEEDED(sq_compilebuffer(m_hVM, &bufState, "unnamed", -1, SQTrue)))
	{
		SQObject hScript;
		sq_getstackobj(m_hVM, -1, &hScript);

		sq_addref(m_hVM, &hScript);
		sq_pop(m_hVM, 1);

		if (ExecuteFunction((HSCRIPT)&hScript, NULL, 0, NULL, NULL) == SCRIPT_DONE)
			success = true;

		sq_release(m_hVM, &hScript);
	}

	return success;
}

//---------------------------------------------------------------------------------
// Purpose: executes a function by handle
// Input  : hFunction - 
//			*pArgs - 
//			nArgs - 
//			*pReturn - 
//			hScope - 
// Output : SCRIPT_DONE on success, SCRIPT_ERROR otherwise
//---------------------------------------------------------------------------------
ScriptStatus_t CSquirrelVM::ExecuteFunction(HSCRIPT hFunction, const ScriptVariant_t* const pArgs, unsigned int nArgs, ScriptVariant_t* const pReturn, HSCRIPT hScope)
{
	const SQObjectPtr* const f = reinterpret_cast<SQObjectPtr*>(hFunction);

	const SQClosure* const closure = _closure(*f);
	const SQFunctionProto* const fp = _funcproto(closure->_function);

	// Only bother doing a timer if the funcproto is not nullptr.
	// This should always be true unless something has gone badly wrong.
	const bool hasFuncProto = fp != nullptr;
	const char* functionName = hasFuncProto ? _stringval(fp->_funcname) : "(no funcproto)";

	Assert(hasFuncProto);
	CFastTimer callTimer;

	// Start a timer for any named function call
	if (hasFuncProto)
		callTimer.Start();

	// NOTE: pArgs and pReturn are most likely of type 'ScriptVariant_t', needs to be reversed.
	const ScriptStatus_t result = CSquirrelVM__ExecuteFunction(this, hFunction, pArgs, nArgs, pReturn, hScope);

	if (hasFuncProto)
	{
		// End the timer as soon as possible after the call has completed to make sure the time is accurate.
		callTimer.End();

		const int printMode = script_profile_codecalls.GetInt();

		// If print mode is not "none"
		if (printMode > 0)
		{
			const double durationMS = callTimer.GetDuration().GetMillisecondsF();

			// If printMode is set to "all", or the duration is greater than or equal to one millisecond.
			if (printMode == 2 || (printMode == 1 && durationMS >= 1.f))
				Msg(this->GetNativeContext(), "Script function '%s' took %.3fms\n", functionName, durationMS);
		}
	}

	return result;
}

ScriptStatus_t Script_ExecuteFunction(CSquirrelVM* s, HSCRIPT hFunction, const ScriptVariant_t* const pArgs, unsigned int nArgs, ScriptVariant_t* const pReturn, HSCRIPT hScope)
{
	return s->ExecuteFunction(hFunction, pArgs, nArgs, pReturn, hScope);
}

//---------------------------------------------------------------------------------
// Purpose: executes a code callback
// Input  : *name - 
// Output : true on success, false otherwise
//---------------------------------------------------------------------------------
bool CSquirrelVM::ExecuteCodeCallback(const SQChar* const name)
{
	return CSquirrelVM__ExecuteCodeCallback(this, name);
}

//---------------------------------------------------------------------------------
// Purpose: registers a code function
// Input  : *binding - 
//			useTypeCompiler - 
//---------------------------------------------------------------------------------
SQRESULT CSquirrelVM::RegisterFunction(ScriptFunctionBinding_t* const binding, const bool useTypeCompiler)
{
	SQRESULT results = CSquirrelVM__RegisterFunction(this, binding, useTypeCompiler);
	return results;
}

//---------------------------------------------------------------------------------
// Purpose: Finds a function in the squirrel VM
// Input  : *pszFunctionName - 
//			*pszFunctionSig - 
//			 hScope - 
// Output: Function handle on success NULL on failure
//---------------------------------------------------------------------------------
const HSCRIPT CSquirrelVM::FindFunction(const char* const pszFunctionName, const char* const pszFunctionSig, HSCRIPT hScope)
{
	return CSquirrelVM__FindFunction(this, pszFunctionName, pszFunctionSig, hScope);
}

//---------------------------------------------------------------------------------
// Purpose: sets current VM as the global precompiler
// Input  : *name - 
//			value - 
//---------------------------------------------------------------------------------
void CSquirrelVM::SetAsCompiler(RSON::Node_t* rson)
{
	const SQCONTEXT context = GetContext();
	switch (context)
	{
	case SQCONTEXT::SERVER:
	{
		v_Script_SetServerPrecompiler(context, rson);
		break;
	}
	case SQCONTEXT::CLIENT:
	case SQCONTEXT::UI:
	{
		v_Script_SetClientPrecompiler(context, rson);
		break;
	}
	}
}

//---------------------------------------------------------------------------------
// Purpose: prints the output of each VM to the console
// Input  : *sqvm - 
//			*fmt - 
//			... - 
//---------------------------------------------------------------------------------
SQRESULT Script_PrintFunc(HSQUIRRELVM v, SQChar* fmt, ...)
{
	eDLL_T remoteContext;
	// We use the sqvm pointer as index for SDK usage as the function prototype has to match assembly.
	// The compiler 'pointer truncation' warning couldn't be avoided, but it's safe to ignore it here.
#pragma warning(push)
#pragma warning(disable : 4302 4311)
	switch (static_cast<SQCONTEXT>(reinterpret_cast<int>(v)))
#pragma warning(pop)
	{
	case SQCONTEXT::SERVER:
		remoteContext = eDLL_T::SCRIPT_SERVER;
		break;
	case SQCONTEXT::CLIENT:
		remoteContext = eDLL_T::SCRIPT_CLIENT;
		break;
	case SQCONTEXT::UI:
		remoteContext = eDLL_T::SCRIPT_UI;
		break;
	case SQCONTEXT::NONE:
		remoteContext = eDLL_T::NONE;
		break;
	default:

		SQCONTEXT scriptContext = v->GetContext();
		switch (scriptContext)
		{
		case SQCONTEXT::SERVER:
			remoteContext = eDLL_T::SCRIPT_SERVER;
			break;
		case SQCONTEXT::CLIENT:
			remoteContext = eDLL_T::SCRIPT_CLIENT;
			break;
		case SQCONTEXT::UI:
			remoteContext = eDLL_T::SCRIPT_UI;
			break;
		default:
			remoteContext = eDLL_T::NONE;
			break;
		}
		break;
	}

	// Determine whether this is an info or warning log.
	const bool bLogLevelOverride = (g_bSQAuxError || (g_bSQAuxBadLogic && v == g_pErrorVM));
	LogLevel_t level = LogLevel_t(script_show_output.GetInt());
	LogType_t type = bLogLevelOverride ? LogType_t::SQ_WARNING : LogType_t::SQ_INFO;

	// Always log script related problems to the console.
	if (type == LogType_t::SQ_WARNING &&
		level == LogLevel_t::LEVEL_DISK_ONLY)
	{
		level = LogLevel_t::LEVEL_CONSOLE;
	}

	va_list args;
	va_start(args, fmt);
	CoreMsgV(type, level, remoteContext, "squirrel_re", fmt, args);
	va_end(args);

	return SQ_OK;
}

//---------------------------------------------------------------------------------
// Purpose: prints the warnings of each VM to the console
// Input  : *v -
//          nformatstringidx -  
//---------------------------------------------------------------------------------
SQBool Script_WarningFunc(HSQUIRRELVM v, SQInteger nformatstringidx)
{
	SQInteger strLen = 0;
	SQChar* str = nullptr;

	const SQRESULT result = v_sqstd_format(v, nformatstringidx, SQTrue, &strLen, &str);

	const SQCONTEXT scriptContext = v->GetContext();
	eDLL_T remoteContext;

	switch (scriptContext)
	{
	case SQCONTEXT::SERVER:
		remoteContext = eDLL_T::SCRIPT_SERVER;
		break;
	case SQCONTEXT::CLIENT:
		remoteContext = eDLL_T::SCRIPT_CLIENT;
		break;
	case SQCONTEXT::UI:
		remoteContext = eDLL_T::SCRIPT_UI;
		break;
	default:
		remoteContext = eDLL_T::NONE;
		break;
	}

	CoreMsg(LogType_t::SQ_WARNING, static_cast<LogLevel_t>(script_show_warning.GetInt()),
		remoteContext, NO_ERROR, "squirrel_re(warning)", "%s", str);

	return SQ_SUCCEEDED(result);
}

//---------------------------------------------------------------------------------
// Native Squirrel API Dumper (-dumpscriptapi)
// Captures exact functions, classes/methods, root globals, constants & enums
// per VM (SERVER / CLIENT / UI) for the standalone skyhook-sqc compiler.
//---------------------------------------------------------------------------------
namespace
{
	struct NativeFuncRecord_t
	{
		std::string name;
		std::string returnType;
		std::string parameters;
		bool variadic = false;
	};

	struct NativeClassRecord_t
	{
		std::string name;
		std::string classname;
		std::string baseName;
		std::map<std::string, NativeFuncRecord_t> methods;
	};

	struct VMApiDump_t
	{
		std::map<std::string, NativeFuncRecord_t> functions;
		std::map<std::string, NativeClassRecord_t> classes;
	};

	std::mutex s_apiDumpMutex;
	VMApiDump_t s_apiDumps[(int)SQCONTEXT::COUNT];

	static bool IsApiDumpEnabled()
	{
		static int s_cached = -1;
		if (s_cached < 0)
			s_cached = (CommandLine() && CommandLine()->CheckParm("-dumpscriptapi")) ? 1 : 0;
		return s_cached == 1;
	}
}

static void Script_ResetApiDumpForContext(SQCONTEXT context)
{
	if (IsApiDumpEnabled() && (int)context >= 0 && (int)context < (int)SQCONTEXT::COUNT)
	{
		std::lock_guard<std::mutex> lock(s_apiDumpMutex);
		s_apiDumps[(int)context].functions.clear();
		s_apiDumps[(int)context].classes.clear();
	}
}

namespace
{

	static const char* FieldTypeToSquirrelName(const ScriptDataType_t eType)
	{
		switch (eType)
		{
		case FIELD_VOID:      return "void";
		case FIELD_FLOAT:     return "float";
		case FIELD_CSTRING:   return "string";
		case FIELD_VECTOR:    return "vector";
		case FIELD_INTEGER:   return "int";
		case FIELD_EHANDLE:   return "entity";
		case FIELD_BOOLEAN:   return "bool";
		case FIELD_CHARACTER: return "int";
		case FIELD_HSCRIPT:   return "var";
		case FIELD_VARIANT:   return "var";
		case FIELD_ARRAY:     return "array";
		case FIELD_TABLE:     return "table";
		case FIELD_ASSET:     return "asset";
		case FIELD_OSTRING:   return "string ornull";
		case FIELD_NULL:      return "void";
		default:              return "var";
		}
	}

	static const char* SqObjTypeName(const SQObjectType t)
	{
		switch (t)
		{
		case OT_NULL:           return "null";
		case OT_INTEGER:        return "int";
		case OT_FLOAT:          return "float";
		case OT_BOOL:           return "bool";
		case OT_STRING:         return "string";
		case OT_TABLE:          return "table";
		case OT_ARRAY:          return "array";
		case OT_USERDATA:       return "userdata";
		case OT_CLOSURE:        return "closure";
		case OT_NATIVECLOSURE:  return "nativeclosure";
		case OT_ASSET:          return "asset";
		case OT_USERPOINTER:    return "userpointer";
		case OT_THREAD:         return "thread";
		case OT_CLASS:          return "class";
		case OT_INSTANCE:       return "instance";
		case OT_WEAKREF:        return "weakref";
		case OT_VECTOR:         return "vector";
		case OT_STRUCTDEF:      return "structdef";
		case OT_STRUCTINSTANCE: return "structinstance";
		case OT_ENTITY:         return "entity";
		default:                return "var";
		}
	}

	static bool Hook_RegisterClass(CSquirrelVM* s, ScriptClassDescriptor_t* pClassDesc)
	{
		if (IsApiDumpEnabled() && s && pClassDesc && pClassDesc->m_ScriptName && pClassDesc->m_ScriptName[0])
		{
			const SQCONTEXT ctx = s->GetContext();
			if ((int)ctx >= 0 && (int)ctx < (int)SQCONTEXT::COUNT)
			{
				std::lock_guard<std::mutex> lock(s_apiDumpMutex);
				NativeClassRecord_t& rec = s_apiDumps[(int)ctx].classes[pClassDesc->m_ScriptName];
				rec.name = pClassDesc->m_ScriptName;
				rec.classname = pClassDesc->m_Classname ? pClassDesc->m_Classname : "";
				rec.baseName = (pClassDesc->m_BaseDesc && pClassDesc->m_BaseDesc->m_ScriptName)
					? pClassDesc->m_BaseDesc->m_ScriptName : "";
			}
		}
		return CSquirrelVM__RegisterClass(s, pClassDesc);
	}

	static SQRESULT Hook_RegisterFunctionGuts(CSquirrelVM* s, ScriptFunctionBinding_t* binding, ScriptClassDescriptor_t* pClassDesc, const bool useTypeCompiler, const bool unk)
	{
		if (IsApiDumpEnabled() && s && binding && binding->m_Descriptor.m_ScriptName && binding->m_Descriptor.m_ScriptName[0])
		{
			const SQCONTEXT ctx = s->GetContext();
			if ((int)ctx >= 0 && (int)ctx < (int)SQCONTEXT::COUNT)
			{
				NativeFuncRecord_t fn;
				fn.name = binding->m_Descriptor.m_ScriptName;
				fn.variadic = binding->m_bHasVariadicArgs;

				if (binding->m_Descriptor.m_ReturnType && binding->m_Descriptor.m_ReturnType[0])
					fn.returnType = binding->m_Descriptor.m_ReturnType;
				else
					fn.returnType = FieldTypeToSquirrelName(binding->m_ReturnType);

				if (binding->m_Descriptor.m_Parameters && binding->m_Descriptor.m_Parameters[0])
				{
					fn.parameters = binding->m_Descriptor.m_Parameters;
				}
				else if (!useTypeCompiler && binding->m_Parameters.Count() > 0)
				{
					std::string paramStr;
					for (int i = 0; i < binding->m_Parameters.Count(); ++i)
					{
						if (i > 0) paramStr += ", ";
						paramStr += FieldTypeToSquirrelName(binding->m_Parameters[i]);
						paramStr += " arg" + std::to_string(i);
					}
					fn.parameters = paramStr;
				}

				std::lock_guard<std::mutex> lock(s_apiDumpMutex);
				VMApiDump_t& dump = s_apiDumps[(int)ctx];
				if (pClassDesc && pClassDesc->m_ScriptName && pClassDesc->m_ScriptName[0])
				{
					NativeClassRecord_t& cls = dump.classes[pClassDesc->m_ScriptName];
					if (cls.name.empty())
					{
						cls.name = pClassDesc->m_ScriptName;
						cls.classname = pClassDesc->m_Classname ? pClassDesc->m_Classname : "";
						cls.baseName = (pClassDesc->m_BaseDesc && pClassDesc->m_BaseDesc->m_ScriptName)
							? pClassDesc->m_BaseDesc->m_ScriptName : "";
					}
					cls.methods[fn.name] = std::move(fn);
				}
				else
				{
					dump.functions[fn.name] = std::move(fn);
				}
			}
		}
		return CSquirrelVM__RegisterFunctionGuts(s, binding, pClassDesc, useTypeCompiler, unk);
	}
}

void Script_DumpNativeAPI_OnPrecompile(CSquirrelVM* const s)
{
	if (!IsApiDumpEnabled() || !s || !s->GetVM())
		return;

	const SQCONTEXT ctx = s->GetContext();
	if ((int)ctx < 0 || (int)ctx >= (int)SQCONTEXT::COUNT)
		return;

	static const char* kCtxNames[] = { "server", "client", "ui" };
	const char* ctxName = kCtxNames[(int)ctx];
	HSQUIRRELVM v = s->GetVM();

	std::lock_guard<std::mutex> lock(s_apiDumpMutex);
	VMApiDump_t& dump = s_apiDumps[(int)ctx];

	// Collect root table entries (stdlib functions, native globals, class tables)
	std::map<std::string, std::string> rootGlobals;
	std::map<std::string, std::set<std::string>> rootSubTables;
	if (sq_istable(v->_roottable))
	{
		SQTable* rt = _table(v->_roottable);
		if (rt && rt->_nodes && rt->_numofnodes > 0)
		{
			SQ_FOR_EACH_TABLE(rt, i)
			{
				const SQTable::_HashNode& node = rt->_nodes[i];
				if (!sq_isstring(node.key))
					continue;
				const char* k = _stringval(node.key);
				if (!k || !k[0])
					continue;
				rootGlobals[k] = SqObjTypeName(sq_type(node.val));

				if (sq_isclass(node.val))
				{
					SQClass* cls = _class(node.val);
					if (cls && cls->_members && cls->_members->_nodes)
					{
						NativeClassRecord_t& crecord = dump.classes[k];
						if (crecord.name.empty())
							crecord.name = k;
						SQTable* mt = cls->_members;
						SQ_FOR_EACH_TABLE(mt, j)
						{
							const SQTable::_HashNode& mnode = mt->_nodes[j];
							if (!sq_isstring(mnode.key))
								continue;
							const char* mk = _stringval(mnode.key);
							if (mk && mk[0] && crecord.methods.find(mk) == crecord.methods.end())
							{
								NativeFuncRecord_t mfn;
								mfn.name = mk;
								mfn.returnType = "var";
								mfn.variadic = true;
								crecord.methods[mk] = std::move(mfn);
							}
						}
					}
				}
				else if (sq_istable(node.val))
				{
					SQTable* sub = _table(node.val);
					if (sub && sub->_nodes && sub->_numofnodes > 0 && sub != rt)
					{
						auto& keys = rootSubTables[k];
						SQ_FOR_EACH_TABLE(sub, j)
						{
							const SQTable::_HashNode& snode = sub->_nodes[j];
							if (sq_isstring(snode.key))
								keys.insert(_stringval(snode.key));
						}
					}
				}
			}
		}
	}

	// Collect consttable (native constants & native enum tables)
	struct ConstVal_t { std::string type; int64_t iVal = 0; double fVal = 0.0; std::string sVal; };
	std::map<std::string, ConstVal_t> constants;
	std::map<std::string, std::map<std::string, int64_t>> enums;

	sq_startconsttable(v);
	SQObjectPtr constObj = stack_get(v, -1);
	if (sq_istable(constObj))
	{
		SQTable* ct = _table(constObj);
		if (ct && ct->_nodes && ct->_numofnodes > 0)
		{
			SQ_FOR_EACH_TABLE(ct, i)
			{
				const SQTable::_HashNode& node = ct->_nodes[i];
				if (!sq_isstring(node.key))
					continue;
				const char* k = _stringval(node.key);
				if (!k || !k[0])
					continue;

				const SQObjectType vt = sq_type(node.val);
				if (vt == OT_TABLE)
				{
					SQTable* et = _table(node.val);
					if (et && et->_nodes && et->_numofnodes > 0)
					{
						auto& emap = enums[k];
						SQ_FOR_EACH_TABLE(et, j)
						{
							const SQTable::_HashNode& enode = et->_nodes[j];
							if (!sq_isstring(enode.key))
								continue;
							const char* ek = _stringval(enode.key);
							if (!ek || !ek[0])
								continue;
							int64_t ev = 0;
							if (sq_isinteger(enode.val)) ev = _integer(enode.val);
							else if (sq_isbool(enode.val)) ev = _bool(enode.val) ? 1 : 0;
							emap[ek] = ev;
						}
					}
				}
				else
				{
					ConstVal_t cval;
					cval.type = SqObjTypeName(vt);
					if (vt == OT_INTEGER) cval.iVal = _integer(node.val);
					else if (vt == OT_BOOL) cval.iVal = _bool(node.val) ? 1 : 0;
					else if (vt == OT_FLOAT) cval.fVal = _float(node.val);
					else if (vt == OT_STRING) cval.sVal = _stringval(node.val);
					constants[k] = std::move(cval);
				}
			}
		}
	}
	sq_endconsttable(v);

	// Serialize JSON
	rapidjson::StringBuffer sb;
	rapidjson::PrettyWriter<rapidjson::StringBuffer> w(sb);
	w.SetIndent(' ', 2);
	w.StartObject();

	w.Key("vm"); w.String(ctxName);

	w.Key("functions"); w.StartObject();
	for (const auto& [fname, fn] : dump.functions)
	{
		w.Key(fname.c_str()); w.StartObject();
		w.Key("return"); w.String(fn.returnType.c_str());
		w.Key("params"); w.String(fn.parameters.c_str());
		if (fn.variadic) { w.Key("variadic"); w.Bool(true); }
		w.EndObject();
	}
	w.EndObject();

	w.Key("classes"); w.StartObject();
	for (const auto& [cname, cls] : dump.classes)
	{
		w.Key(cname.c_str()); w.StartObject();
		if (!cls.baseName.empty()) { w.Key("base"); w.String(cls.baseName.c_str()); }
		if (!cls.classname.empty() && cls.classname != cname) { w.Key("classname"); w.String(cls.classname.c_str()); }
		w.Key("methods"); w.StartObject();
		for (const auto& [mname, mfn] : cls.methods)
		{
			w.Key(mname.c_str()); w.StartObject();
			w.Key("return"); w.String(mfn.returnType.c_str());
			w.Key("params"); w.String(mfn.parameters.c_str());
			if (mfn.variadic) { w.Key("variadic"); w.Bool(true); }
			w.EndObject();
		}
		w.EndObject();
		w.EndObject();
	}
	w.EndObject();

	w.Key("root_globals"); w.StartObject();
	for (const auto& [gname, gtype] : rootGlobals)
	{
		w.Key(gname.c_str()); w.String(gtype.c_str());
	}
	w.EndObject();

	w.Key("root_tables"); w.StartObject();
	for (const auto& [tname, keys] : rootSubTables)
	{
		w.Key(tname.c_str()); w.StartArray();
		for (const auto& tk : keys) w.String(tk.c_str());
		w.EndArray();
	}
	w.EndObject();

	w.Key("constants"); w.StartObject();
	for (const auto& [cname, cval] : constants)
	{
		w.Key(cname.c_str());
		if (cval.type == "int") w.Int64(cval.iVal);
		else if (cval.type == "bool") w.Bool(cval.iVal != 0);
		else if (cval.type == "float") w.Double(cval.fVal);
		else if (cval.type == "string") w.String(cval.sVal.c_str());
		else w.Null();
	}
	w.EndObject();

	w.Key("enums"); w.StartObject();
	for (const auto& [ename, members] : enums)
	{
		w.Key(ename.c_str()); w.StartObject();
		for (const auto& [mname, mval] : members)
		{
			w.Key(mname.c_str()); w.Int64(mval);
		}
		w.EndObject();
	}
	w.EndObject();

	w.EndObject();

	const std::string outPath = std::string("platform/script_api_") + ctxName + ".json";
	std::ofstream ofs(outPath, std::ios::binary | std::ios::trunc);
	if (ofs.is_open())
	{
		ofs.write(sb.GetString(), sb.GetSize());
		ofs.close();
		Msg(eDLL_T::ENGINE, "Dumped %s native Squirrel API -> %s (%zu funcs, %zu classes, %zu globals, %zu consts, %zu enums)\n",
			ctxName, outPath.c_str(), dump.functions.size(), dump.classes.size(), rootGlobals.size(), constants.size(), enums.size());
	}
}

//---------------------------------------------------------------------------------
void VSquirrel::Detour(const bool bAttach) const
{
	DetourSetup(&CSquirrelVM__Init, &CSquirrelVM::Init, bAttach);
	DetourSetup(&CSquirrelVM__DestroySignalEntryListHead, &CSquirrelVM::DestroySignalEntryListHead, bAttach);
	DetourSetup(&CSquirrelVM__RegisterFunctionGuts, &Hook_RegisterFunctionGuts, bAttach);
	DetourSetup(&CSquirrelVM__RegisterClass, &Hook_RegisterClass, bAttach);
	DetourSetup(&CSquirrelVM__ExecuteFunction, &Script_ExecuteFunction, bAttach);

	DetourSetup(&v_Script_PrintFunc, &Script_PrintFunc, bAttach);
	DetourSetup(&v_Script_WarningFunc, &Script_WarningFunc, bAttach);
}
