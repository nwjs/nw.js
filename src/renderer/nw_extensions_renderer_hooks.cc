#pragma clang diagnostic ignored "-Wexit-time-destructors"

#include "nw_extensions_renderer_hooks.h"
#include "content/public/common/content_features.h"
// nw
#include "content/nw/src/nw_version.h"
#include "content/nw/src/common/shell_switches.h"

#include "build/nwjs_buildflags.h"

// base
#include "base/command_line.h"
#include "base/files/file_util.h"
#include "cppgc/garbage-collected.h"  // NWJS: opaque blink ScriptState slot copy
#include "base/json/json_writer.h"
#include "base/logging.h"
#include "base/i18n/icu_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/strings/string_util.h"
#include "net/base/filename_util.h"
#include "url/gurl.h"
#include "base/threading/thread.h"
#include "base/values.h"
#include "ui/base/resource/resource_bundle.h"

// content
#include "content/public/renderer/v8_value_converter.h"
#include "content/public/common/content_switches.h"
#include "content/renderer/render_frame_impl.h"

#include "content/common/frame.mojom.h"

// extensions
#include "extensions/renderer/dispatcher.h"
#include "extensions/renderer/renderer_extension_registry.h"
#include "extensions/renderer/script_context.h"
#include "extensions/common/extension.h"
#include "extensions/common/manifest.h"
#include "extensions/common/manifest_constants.h"
#include "extensions/renderer/native_extension_bindings_system.h"
#include "extensions/common/extension_features.h"

#include "extensions/grit/extensions_renderer_resources.h"

// third_party/blink/
#include "third_party/blink/public/web/web_document.h"
#include "third_party/blink/public/web/web_local_frame.h"
#include "third_party/blink/public/web/web_script_source.h"
#include "third_party/blink/public/web/web_view.h"
#include "third_party/blink/renderer/platform/bindings/script_forbidden_scope.h"
#include "third_party/blink/public/common/features.h"
#include "third_party/blink/public/web/blink.h"
#include "third_party/blink/renderer/platform/bindings/dom_wrapper_world.h"
#pragma clang diagnostic ignored "-Wimplicit-const-int-float-conversion"
#include "third_party/blink/renderer/bindings/core/v8/v8_binding_for_core.h"
#include "third_party/blink/renderer/platform/wtf/casting.h"

#define INSIDE_BLINK 1
#include "third_party/blink/renderer/core/frame/web_local_frame_impl.h"

#include "third_party/node-nw/src/node_webkit.h"

// gen
#include "nw/id/commit.h"

// NEED TO STAY SYNC WITH NODE
#ifndef NODE_CONTEXT_EMBEDDER_DATA_INDEX
#define NODE_CONTEXT_EMBEDDER_DATA_INDEX 32
#endif

#if defined(OS_WIN)
#define _USE_MATH_DEFINES
#include <math.h>
#endif

using extensions::ScriptContext;
using extensions::Extension;
using extensions::RendererExtensionRegistry;
using extensions::Dispatcher;

using blink::WebScriptSource;

namespace manifest_keys = extensions::manifest_keys;

#if defined(COMPONENT_BUILD) && defined(WIN32)
#define NW_HOOK_MAP(type, sym, fn) BASE_EXPORT type fn;
#define BLINK_HOOK_MAP(type, sym, fn) BLINK_EXPORT type fn;
#define PLATFORM_HOOK_MAP(type, sym, fn) PLATFORM_EXPORT type fn;
#else
#define NW_HOOK_MAP(type, sym, fn) extern type fn;
#define BLINK_HOOK_MAP(type, sym, fn) extern type fn;
#define PLATFORM_HOOK_MAP(type, sym, fn) extern type fn;
#endif
#include "content/nw/src/common/node_hooks.h"
#undef NW_HOOK_MAP

namespace nw {

namespace {
std::string g_extension_id, g_extension_root;
extensions::Dispatcher* g_dispatcher = NULL;

static inline v8::Local<v8::String> v8_str(const char* x) {
  v8::Isolate* isolate = v8::Isolate::GetCurrent();
  return v8::String::NewFromUtf8(isolate, x, v8::NewStringType::kNormal).ToLocalChecked();
}

v8::Handle<v8::Value> CallNWTickCallback(void* env, const v8::Handle<v8::Value> ret) {
  v8::HandleScope handle_scope(v8::Isolate::GetCurrent());
  v8::MicrotasksScope microtasks(v8::Isolate::GetCurrent()->GetCurrentContext(), v8::MicrotasksScope::kDoNotRunMicrotasks);
  g_call_tick_callback_fn(env);
  return Undefined(v8::Isolate::GetCurrent());
}

v8::Handle<v8::Value> CreateNW(ScriptContext* context,
                               v8::Handle<v8::Object> node_global,
                               v8::Handle<v8::Context> node_context) {
  v8::Handle<v8::String> nw_string(
                                   v8::String::NewFromUtf8(context->isolate(), "nw", v8::NewStringType::kNormal).ToLocalChecked());
  v8::Handle<v8::Object> global(context->v8_context()->Global());
  v8::Handle<v8::Value> nw(global->Get(context->v8_context(), nw_string).ToLocalChecked());
  if (nw->IsUndefined()) {
    nw = v8::Object::New(context->isolate());;
    //node_context->Enter();
    std::ignore = global->Set(context->v8_context(), nw_string, nw);
    //node_context->Exit();
  }
  return nw;
}

// Returns |value| cast to an object if possible, else an empty handle.
v8::Handle<v8::Object> AsObjectOrEmpty(v8::Handle<v8::Value> value) {
  return value->IsObject() ? value.As<v8::Object>() : v8::Handle<v8::Object>();
}

}

namespace {

// Node's own import hook, wrapped by HostImportModuleFromApp().
HostImportModuleFn g_node_host_import_module_fn = nullptr;

// Node's ESM loader finds packages from a file:// parent URL, but app pages
// are chrome-extension://<app id>/ URLs, so import('pkg') from them failed
// (nwjs/nw.js#8333). For bare specifiers, give Node the page's file in the
// app folder as the referrer. Relative and URL specifiers keep the page's
// URL, so they still fall back to the DOM's resolver as before.
void HostImportModuleFromApp(v8::Local<v8::Context> context,
                             v8::Local<v8::Data> host_defined_options,
                             v8::Local<v8::Value> referrer_resource_url,
                             v8::Local<v8::String> specifier,
                             v8::ModuleImportPhase import_phase,
                             v8::Local<v8::FixedArray> import_attributes,
                             v8::MaybeLocal<v8::Promise>* retval) {
  v8::Isolate* isolate = v8::Isolate::GetCurrent();
  v8::Local<v8::Value> referrer = referrer_resource_url;
  if (!g_extension_id.empty() && !g_extension_root.empty() &&
      !referrer_resource_url.IsEmpty() && referrer_resource_url->IsString()) {
    std::string spec = *v8::String::Utf8Value(isolate, specifier);
    bool bare = !spec.empty() && !base::StartsWith(spec, "/") &&
                !base::StartsWith(spec, "./") &&
                !base::StartsWith(spec, "../") && !GURL(spec).is_valid();
    GURL page(*v8::String::Utf8Value(isolate, referrer_resource_url));
    if (bare && page.SchemeIs("chrome-extension") &&
        page.host() == g_extension_id) {
      std::string root = net::FilePathToFileURL(
          base::FilePath::FromUTF8Unsafe(g_extension_root)).spec();
      if (base::EndsWith(root, "/"))
        root.pop_back();
      // page.path() starts with "/" and is already escaped.
      std::string file_url = root + std::string(page.path());
      v8::Local<v8::String> file_referrer;
      if (v8::String::NewFromUtf8(isolate, file_url.c_str()).ToLocal(&file_referrer))
        referrer = file_referrer;
    }
  }
  g_node_host_import_module_fn(context, host_defined_options, referrer,
                               specifier, import_phase, import_attributes,
                               retval);
}

}  // namespace

const std::string& get_main_extension_id() {
  return g_extension_id;
}

const char* GetChromiumVersion();

// renderer

void WebWorkerNewThreadHook(const char* name, bool* is_node) {
  const base::CommandLine& command_line =
      *base::CommandLine::ForCurrentProcess();
  if (!command_line.HasSwitch(switches::kEnableNodeWorker))
    return;
  if (!strcmp(name, "DedicatedWorker thread") || !strcmp(name, "SharedWorker thread") || !strcmp(name, "ServiceWorker thread"))
    *is_node = true;
}

void WebWorkerStartThreadHook(blink::Frame* frame, const char* path, std::string* script, bool* isNodeJS) {
  std::string root_path;
  const base::CommandLine& command_line =
      *base::CommandLine::ForCurrentProcess();
  if (!command_line.HasSwitch(switches::kEnableNodeWorker)) {
    *isNodeJS = false;
    return;
  }
  if (frame) {
    v8::Isolate* isolate = v8::Isolate::GetCurrent();
    v8::HandleScope scope(isolate);
    blink::WebFrame* web_frame = blink::WebFrame::FromCoreFrame(frame);
    blink::WebLocalFrame* local_frame = web_frame->ToWebLocalFrame();
    v8::Local<v8::Context> v8_context = local_frame->MainWorldScriptContext();
    ScriptContext* script_context =
      g_dispatcher->script_context_set().GetByV8Context(v8_context);
    if (!script_context || !script_context->extension())
      return;
    root_path = g_extension_root;
  } else {
    root_path = *script;
  }
  std::string url_path(path);
#if defined(OS_WIN)
    base::ReplaceChars(root_path, "\\", "\\\\", &root_path);
#endif
    base::ReplaceChars(root_path, "'", "\\'", &root_path);
    base::ReplaceChars(url_path, "'", "\\'", &url_path);
  *script  = "global.__filename = '" + url_path + "';";
  *script += "global.__dirname  = '" + root_path + "';";
  *script += "{ let root = '" + root_path + "';"
    "  let p = '" + url_path + "';"
    "process.mainModule.filename = root + p;"
    "process.mainModule.paths = global.require('module')._nodeModulePaths(process.cwd());"
    "process.mainModule.loaded = true;"
    "}";
}

// NWJS: opaque stand-in for blink's ScriptState (a cppgc object) so the
// per-context data slot (v8ContextPerContextDataIndex) can be copied with
// v8's cppgc-typed embedder data API, which is the only public API for
// CppHeapPointerTag access. See the copy in ContextCreationHook().
class NwScriptStateSlot : public cppgc::GarbageCollected<NwScriptStateSlot> {
 public:
  void Trace(cppgc::Visitor*) const {}
};

void ContextCreationHook(blink::WebLocalFrame* frame, ScriptContext* context) {
  v8::Isolate* isolate = context->isolate();

  const Extension* extension = context->extension();
  std::string extension_root;

  if (g_extension_id.empty() && extension)
    g_extension_id = extension->id();

  bool nodejs_enabled = true;
  const base::CommandLine& command_line =
    *base::CommandLine::ForCurrentProcess();
  bool worker_support = command_line.HasSwitch(switches::kEnableNodeWorker);

  if (extension) {
    nodejs_enabled = extension->manifest()->FindBoolPath(manifest_keys::kNWJSEnableNode).value_or(true);
    extension_root = extension->path().AsUTF8Unsafe();
  } else {
    extension_root = command_line.GetSwitchValuePath(switches::kNWAppPath).AsUTF8Unsafe();
  }
  g_extension_root = extension_root;

  if (!nodejs_enabled)
    return;

  blink::set_web_worker_hooks((void*)WebWorkerStartThreadHook);
  g_web_worker_thread_new_fn = (VoidPtr2Fn)WebWorkerNewThreadHook;
  if (!g_is_node_initialized_fn())
    g_setup_nwnode_fn(0, nullptr, worker_support);
  if (g_host_import_module_fn &&
      g_host_import_module_fn != HostImportModuleFromApp) {
    g_node_host_import_module_fn = g_host_import_module_fn;
    g_host_import_module_fn = HostImportModuleFromApp;
  }

  bool mixed_context = false;
  bool node_init_run = false;
  bool nwjs_guest_nw = command_line.HasSwitch("nwjs-guest-nw");

  if (extension)
    mixed_context = extension->manifest()->FindBoolPath(manifest_keys::kNWJSMixedContext).value_or(false);
  if (!mixed_context) {
    mixed_context = command_line.HasSwitch("mixed-context");
  }
  // handle navigation in webview #5622
  if (nwjs_guest_nw)
    mixed_context = true;
  v8::Local<v8::Context> node_context;
  g_get_node_context_fn(&node_context);
  if (node_context.IsEmpty() || mixed_context) {
    node_init_run = true;
    {
      std::vector<std::string> words;
      words.push_back("node");
      const std::string* main_fn;

      if (command_line.HasSwitch(::switches::kNodeOptions)) {
        std::string node_options =
            command_line.GetSwitchValueASCII(::switches::kNodeOptions);
        std::vector<std::string> option_list = base::SplitString(
            node_options, ",", base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY);
        for (const auto& option : option_list) {
          words.push_back(option);
        }
      }

      if (mixed_context)
        words.push_back("--nw-mixed-context");

      if (extension && (main_fn = extension->manifest()->FindStringPath("node-main"))) {
	std::stringstream ss(*main_fn);
	std::string word;

	while (ss >> word) {
	  words.push_back(word);
	}

      }

      int argc = words.size();

      char** argv = new char*[argc + 1];

      for (int i = 0; i < argc; ++i) {
	argv[i] = new char[words[i].size() + 1];
	std::strcpy(argv[i], words[i].c_str());
      }

      argv[argc] = nullptr;


      v8::Isolate* isolate_c = v8::Isolate::GetCurrent();
      v8::HandleScope scope(isolate_c);

      g_set_nw_tick_callback_fn(&CallNWTickCallback);
      v8::Local<v8::Context> dom_context;
      bool is_background_page = extension &&
        (context->url().host() == extension->id()) &&
        (context->url().path() == "/_generated_background_page.html");
      if (node_context.IsEmpty() && !mixed_context && !is_background_page) {
        dom_context = v8::Context::New(isolate_c);
        // v8ContextPerContextDataIndex (2): blink stores its ScriptState*
        // here tagged with blink's CppHeapPointerTag::kScriptStateTag
        // (cpp_heap_external_tag.h: kBlinkNonWrappableTagRange.first
        // (0x7200) + 2).
        // Copy it with the same tag so blink's ScriptState::From() keeps
        // working in the node context; kEmbedderDataTypeTagDefault no longer
        // sees the value since v8 d04704a20fc enforces exact tag matching.
        // NwScriptStateSlot is an opaque stand-in for v8's cppgc-typed API
        // (the raw pointer overloads are private).
        constexpr v8::CppHeapPointerTag kScriptStateTag =
            static_cast<v8::CppHeapPointerTag>(29186);
        NwScriptStateSlot* data =
            context->v8_context()
                ->GetAlignedPointerFromEmbedderData<NwScriptStateSlot>(
                    isolate_c, 2, kScriptStateTag); //v8ContextPerContextDataIndex
        // NW.js uses embedder data slots beyond the Chromium defaults (index
        // 50 holds the security token marker); V8 is built with a
        // v8_embedder_data_array_size that covers them (v8/BUILD.gn).
        dom_context->SetAlignedPointerInEmbedderDataV2(2, data,
                                                      kScriptStateTag);
      } else
        dom_context = context->v8_context();
      dom_context->SetAlignedPointerInEmbedderDataV2(50, (void*)0x08110800, v8::kEmbedderDataTypeTagDefault);
      v8::MicrotasksScope microtasks(isolate_c, dom_context->GetMicrotaskQueue(),
				     v8::MicrotasksScope::kDoNotRunMicrotasks);
      if (!mixed_context)
        g_set_node_context_fn(isolate_c, &dom_context);
      dom_context->SetSecurityToken(v8::String::NewFromUtf8(isolate_c, "nw-token", v8::NewStringType::kNormal).ToLocalChecked());
      dom_context->Enter();

      g_start_nw_instance_fn(argc, argv, dom_context, (void*)base::i18n::GetRawIcuMemory());
      {
#if BUILDFLAG(NWJS_SDK)
        std::string flavor = "sdk";
#else
        std::string flavor = "normal";
#endif
        v8::Local<v8::Script> script =
          v8::Script::Compile(dom_context, v8::String::NewFromUtf8(isolate_c,
                                                      (std::string("process.versions['nw'] = '" NW_VERSION_STRING "';") +
                                                       "process.versions['node-webkit'] = '" NW_VERSION_STRING "';"
                                                       "process.versions['nw-commit-id'] = '" NW_COMMIT_HASH "';"
                                                       "process.versions['nw-flavor'] = '" + flavor + "';"
                                                       "process.versions['chromium'] = '" + GetChromiumVersion() + "';").c_str(), v8::NewStringType::kNormal
                                                                   ).ToLocalChecked()).ToLocalChecked();
        std::ignore = script->Run(dom_context);
      }

      if (extension && (main_fn = extension->manifest()->FindStringPath(manifest_keys::kNWJSInternalMainFilename))) {
        v8::Local<v8::Script> script = v8::Script::Compile(dom_context, v8::String::NewFromUtf8(isolate_c,
                                                                                                ("global.__filename = '" + *main_fn + "';").c_str(), v8::NewStringType::kNormal).ToLocalChecked()).ToLocalChecked();
        std::ignore = script->Run(dom_context);
      }
      {
        std::string root_path = extension_root;
#if defined(OS_WIN)
        base::ReplaceChars(root_path, "\\", "\\\\", &root_path);
#endif
        base::ReplaceChars(root_path, "'", "\\'", &root_path);
        v8::Local<v8::Script> script = v8::Script::Compile(dom_context, v8::String::NewFromUtf8(isolate_c,
                                                                                                ("global.__dirname = '" + root_path + "';").c_str(), v8::NewStringType::kNormal).ToLocalChecked()).ToLocalChecked();
        std::ignore = script->Run(dom_context);
      }
      if (extension && extension->manifest()->FindBoolPath(manifest_keys::kNWJSContentVerifyFlag).value_or(false)) {
        v8::Local<v8::Script> script =
          v8::Script::Compile(dom_context, v8::String::NewFromUtf8(isolate_c,
                                                      (std::string("global.__nwjs_cv = true;") +
                                                       "global.__nwjs_ext_id = '" + extension->id() + "';").c_str(), v8::NewStringType::kNormal).ToLocalChecked()).ToLocalChecked();

        std::ignore = script->Run(dom_context);
      }

      dom_context->Exit();
    }
  }

  v8::Local<v8::Context> node_context2;
  if (mixed_context)
    node_context2 = context->v8_context();
  else
    g_get_node_context_fn(&node_context2);
  v8::Local<v8::Context> g_context =
    v8::Local<v8::Context>::New(isolate, node_context2);
  v8::Local<v8::Object> node_global = g_context->Global();

  if (!mixed_context) {
    context->v8_context()->SetAlignedPointerInEmbedderDataV2(
        NODE_CONTEXT_EMBEDDER_DATA_INDEX, g_get_node_env_fn(),
        // Must match the tag node uses to write/read this slot
        // (node::EmbedderDataTag::kPerContextData, see
        // Environment::AssignToContext/GetCurrent in node). Writing with
        // kEmbedderDataTypeTagDefault makes node's tagged reads return null.
        static_cast<v8::EmbedderDataTypeTag>(2));
    context->v8_context()->SetSecurityToken(g_context->GetSecurityToken());
  }
  v8::Handle<v8::Object> nw = AsObjectOrEmpty(CreateNW(context, node_global, g_context));

  v8::Local<v8::Array> symbols = v8::Array::New(isolate, 4);
  std::ignore = symbols->Set(context->v8_context(), 0, v8::String::NewFromUtf8(isolate, "global", v8::NewStringType::kNormal).ToLocalChecked());
  std::ignore = symbols->Set(context->v8_context(), 1, v8::String::NewFromUtf8(isolate, "process", v8::NewStringType::kNormal).ToLocalChecked());
  std::ignore = symbols->Set(context->v8_context(), 2, v8::String::NewFromUtf8(isolate, "Buffer", v8::NewStringType::kNormal).ToLocalChecked());
  std::ignore = symbols->Set(context->v8_context(), 3, v8::String::NewFromUtf8(isolate, "require", v8::NewStringType::kNormal).ToLocalChecked());

  g_context->Enter();
  for (unsigned i = 0; i < symbols->Length(); ++i) {
    v8::Local<v8::Value> key = symbols->Get(context->v8_context(), i).ToLocalChecked();
    v8::Local<v8::Value> val = node_global->Get(context->v8_context(), key).ToLocalChecked();
    std::ignore = nw->Set(context->v8_context(), key, val);
    if (nwjs_guest_nw && !node_init_run) {
      //running in nwjs webview and node was initialized in
      //chromedriver automation extension
      std::ignore = context->v8_context()->Global()->Set(context->v8_context(), key, val);
    }
  }
  g_context->Exit();

  // Also under NWESM: without it, require() in the DOM can't find the app's
  // node_modules when there's no node-main (nwjs/nw.js#8333). The script
  // checks for require, which an ES module node-main doesn't define.
  {
    std::string set_nw_script = "'use strict';";
    v8::MicrotasksScope microtasks(isolate, context->v8_context()->GetMicrotaskQueue(),
				   v8::MicrotasksScope::kDoNotRunMicrotasks);
    v8::Context::Scope cscope(context->v8_context());
    // Make node's relative modules work
    std::string root_path = extension_root;
    GURL frame_url = ScriptContext::GetDocumentLoaderURLForFrame(frame);
    std::string url_path(frame_url.path());
#if defined(OS_WIN)
    base::ReplaceChars(root_path, "\\", "\\\\", &root_path);
#endif
    base::ReplaceChars(root_path, "'", "\\'", &root_path);
    base::ReplaceChars(url_path, "'", "\\'", &url_path);
    v8::ScriptOrigin origin(v8::String::NewFromUtf8(isolate, "process_main", v8::NewStringType::kNormal).ToLocalChecked());
    v8::Local<v8::Script> script = v8::Script::Compile(context->v8_context(), v8::String::NewFromUtf8(isolate, (
        set_nw_script +
        // Make node's relative modules work
        "if (typeof nw.process != 'undefined' && "
        "typeof nw.process.mainModule != 'undefined' && "
        "typeof nw.global.require == 'function' && "
        "(!nw.process.mainModule.filename || nw.process.mainModule.filename === 'blank' ||"
        "nw.process.mainModule.filename.indexOf('_generated_background_page.html') >= 0)) {"
        "  let root = '" + root_path + "';"
        "  let p = '" + url_path + "';"
        "nw.process.mainModule.filename = root + p;"
        "nw.process.mainModule.paths = nw.global.require('module')._nodeModulePaths(nw.process.cwd());"
        "nw.process.mainModule.loaded = true;"
        "}").c_str(), v8::NewStringType::kNormal).ToLocalChecked(), &origin).ToLocalChecked();
    CHECK(*script);
    std::ignore = script->Run(context->v8_context());
  }
}

base::FilePath GetRootPathRenderer() {
  base::FilePath ret;
  const Extension* extension = RendererExtensionRegistry::Get()->GetByID(g_extension_id);
  if (!extension)
    return ret;
  if (!(extension->is_extension() || extension->is_platform_app()))
    return ret;
  return extension->path();
}

void TryInjectStartScript(blink::WebLocalFrame* frame, const Extension* extension, bool start) {
  blink::WebView* wv = content::RenderFrameImpl::FromWebFrame(frame)->GetWebView();
  if (!wv)
    return;

  std::string js_fn = start ? wv->GetRendererPreferences().nw_inject_js_doc_start :
                              wv->GetRendererPreferences().nw_inject_js_doc_end;
  if (js_fn.empty())
    return;
  base::FilePath fpath = base::FilePath::FromUTF8Unsafe(js_fn);
  if (!fpath.IsAbsolute()) {
    const Extension* extension2 = nullptr;
    if (!extension2) {
      extension2 = RendererExtensionRegistry::Get()->GetByID(g_extension_id);
      if (!extension2)
        return;
    }
    if (!(extension2->is_extension() || extension2->is_platform_app()))
      return;
    base::FilePath root(extension2->path());
    fpath = root.AppendASCII(js_fn);
  }
  v8::Local<v8::Context> v8_context = frame->MainWorldScriptContext();
  std::string content;
  if (!base::ReadFileToString(fpath, &content)) {
    //LOG(WARNING) << "Failed to load js script file: " << js_file.value();
    return;
  }
  if (!v8_context.IsEmpty()) {
    v8::MicrotasksScope microtasks(v8::Isolate::GetCurrent(), v8_context->GetMicrotaskQueue(),
				   v8::MicrotasksScope::kDoNotRunMicrotasks);
    blink::ScriptForbiddenScope::AllowUserAgentScript script;
    v8::Context::Scope cscope(v8_context);
    // v8::Handle<v8::Value> result;
    frame->ExecuteScriptAndReturnValue(WebScriptSource(blink::WebString::FromUtf8(content)));
  }
}

void DocumentFinishHook(blink::WebLocalFrame* frame,
                         const extensions::Extension* extension,
                         const GURL& effective_document_url) {
  v8::Isolate* isolate = v8::Isolate::GetCurrent();
  v8::HandleScope hscope(isolate);

  TryInjectStartScript(frame, extension, false);
}

void DocumentHook2(bool start, content::RenderFrame* frame, Dispatcher* dispatcher) {
  // ignore the first invocation of this hook for iframe
  // or we'll trigger creating a context with invalid type
  // there will follow another one with valid url
  blink::ScriptForbiddenScope::AllowUserAgentScript script;
  blink::WebLocalFrame* web_frame = frame->GetWebFrame();
  GURL frame_url = ScriptContext::GetDocumentLoaderURLForFrame(web_frame);
  content::RenderFrame* main_frame = frame->GetMainRenderFrame();
  if (!main_frame)
    return;
  if (!frame_url.is_valid() || frame_url.is_empty())
    return;
  v8::Isolate* isolate = v8::Isolate::GetCurrent();
  v8::HandleScope scope(isolate);
  blink::WebFrame* f = frame->GetWebView()->MainFrame();
  if (!f->IsWebLocalFrame())
    return;
  blink::WebLocalFrame* local_frame = f->ToWebLocalFrame();
  v8::Local<v8::Context> v8_context = local_frame->MainWorldScriptContext();
  ScriptContext* script_context =
      dispatcher->script_context_set().GetByV8Context(v8_context);
  if (start)
    TryInjectStartScript(web_frame, script_context ? script_context->extension() : nullptr, true);
  if (!script_context)
    return;
  v8::LocalVector<v8::Value> arguments(isolate);
  v8::Local<v8::Value> window =
    web_frame->MainWorldScriptContext()->Global();
  arguments.push_back(v8::Boolean::New(isolate, start));
  arguments.push_back(window);
  if (base::FeatureList::IsEnabled(::features::kNWNewWin)) {
    auto frame_token = main_frame->GetWebFrame()->GetLocalFrameToken();
    std::string frame_token_string = frame_token.ToString();
    auto return_object = v8::String::NewFromUtf8(
						 isolate, frame_token_string.data(), v8::NewStringType::kNormal,
						 frame_token_string.size());
    arguments.push_back(return_object.ToLocalChecked());

    std::set<raw_ptr<ScriptContext, SetExperimental>> contexts(dispatcher->script_context_set().contexts());
    std::set<raw_ptr<ScriptContext, SetExperimental>>::iterator it = contexts.begin();
    while (it != contexts.end()) {
      ScriptContext* c = *it;
      if (extensions::binding::IsContextValid(c->v8_context())) {
      extensions::ModuleSystem::NativesEnabledScope natives_enabled(c->module_system());
      c->module_system()->CallModuleMethodSafe("nw.Window", "onDocumentStartEnd", &arguments);
      it++;
      }
    }
  } else {
    // need require in m61 since the following CallModuleMethodSafe
    // won't load it anymore: fedbe848f3024dd690f93545a337a2a6fb2aa81f
    extensions::ModuleSystem::NativesEnabledScope natives_enabled(script_context->module_system());
    extensions::NativeExtensionBindingsSystem* binding_sys = (extensions::NativeExtensionBindingsSystem*)dispatcher->bindings_system();
    v8_context->Enter();
    v8::Local<v8::Object> nw_win = binding_sys->GetAPIObjectForTesting(script_context, "nw.Window");
    if (nw_win.IsEmpty())
      binding_sys->GetAPIObjectForTesting(script_context, "nw.Window", true);
    v8_context->Exit();
    script_context->module_system()->CallModuleMethodSafe("nw.Window", "onDocumentStartEnd", &arguments);
  }
}

void DocumentElementHook(blink::WebLocalFrame* frame,
                         const extensions::Extension* extension,
                         const GURL& effective_document_url) {
  // ignore the first invocation of this hook for iframe
  // or we'll trigger creating a context with invalid type
  // there will follow another one with valid url
  blink::ScriptForbiddenScope::AllowUserAgentScript script;
  GURL frame_url = ScriptContext::GetDocumentLoaderURLForFrame(frame);
  if (!frame_url.is_valid() || frame_url.is_empty())
    return;
  content::RenderFrameImpl* render_frame = content::RenderFrameImpl::FromWebFrame(frame);
  content::RenderFrame* main_frame = render_frame->GetMainRenderFrame();
  if (!main_frame)
    return;
  v8::Isolate* isolate = v8::Isolate::GetCurrent();
  v8::HandleScope hscope(isolate);
  frame->GetDocument().GetSecurityOrigin().grantUniversalAccess();
  frame->setNodeJS(true);
  auto* frame_host = render_frame->GetFrameHost();
  frame_host->SetNodeJS(true);
  std::string path(effective_document_url.path());
  v8::Local<v8::Context> v8_context = frame->MainWorldScriptContext();
  std::string root_path = g_extension_root;
  if (!v8_context.IsEmpty()) {
    v8::MicrotasksScope microtasks(v8::Isolate::GetCurrent(),
				   v8_context->GetMicrotaskQueue(),
				   v8::MicrotasksScope::kDoNotRunMicrotasks);
    v8::Context::Scope cscope(v8_context);
    // Make node's relative modules work
#if defined(OS_WIN)
    base::ReplaceChars(root_path, "\\", "\\\\", &root_path);
#endif
    base::ReplaceChars(root_path, "'", "\\'", &root_path);
    base::ReplaceChars(path, "'", "\\'", &path);

    v8::ScriptOrigin origin(v8::String::NewFromUtf8(isolate, "process_main2", v8::NewStringType::kNormal).ToLocalChecked());
    v8::Local<v8::Script> script2 = v8::Script::Compile(v8_context, v8::String::NewFromUtf8(isolate, (
        "'use strict';"
        "if (typeof nw != 'undefined' && typeof __filename == 'undefined') {"
        "  let root = '" + root_path + "';"
        "  let path = '" + path      + "';"
        "nw.__filename = root + path;"
        "nw.__dirname = root;"
        "}").c_str(), v8::NewStringType::kNormal).ToLocalChecked(), &origin).ToLocalChecked();
    CHECK(*script2);
    std::ignore = script2->Run(v8_context);
  }
  content::RenderFrameImpl* rf = content::RenderFrameImpl::FromWebFrame(frame);
  if (!rf)
    return;

  ui::ResourceBundle* resource_bundle = &ui::ResourceBundle::GetSharedInstance();
  std::string_view resource =
      resource_bundle->GetRawDataResource(IDR_NW_PRE13_SHIM_JS);
  if (resource.empty())
    return;
  if (!v8_context.IsEmpty()) {
    v8::MicrotasksScope microtasks(v8::Isolate::GetCurrent(),
				   v8_context->GetMicrotaskQueue(),
				   v8::MicrotasksScope::kDoNotRunMicrotasks);
    v8::Context::Scope cscope(v8_context);
    frame->ExecuteScriptAndReturnValue(WebScriptSource(blink::WebString::FromUtf8(std::string(resource))));
  }
}

void willHandleNavigationPolicy(content::RenderFrame* rf,
                                blink::WebFrame* frame,
                                const blink::WebURLRequest& request,
                                blink::WebNavigationPolicy* policy,
                                blink::WebString* manifest,
                                bool new_win) {
  v8::Isolate* isolate = v8::Isolate::GetCurrent();
  v8::HandleScope scope(isolate);
  blink::WebFrame* f = rf->GetWebView()->MainFrame();
  if (!f->IsWebLocalFrame())
    return;
  blink::WebLocalFrame* local_frame = f->ToWebLocalFrame();
  blink::LocalFrame* core_frame = blink::To<blink::WebLocalFrameImpl>(local_frame)->GetFrame();

  if (core_frame->ContextNotReady(blink::DOMWrapperWorld::MainWorld(isolate)))
    return;
  v8::Handle<v8::Context> v8_context = local_frame->MainWorldScriptContext();
  ScriptContext* script_context =
      g_dispatcher->script_context_set().GetByV8Context(v8_context);
  v8::Context::Scope cscope (v8_context);
  v8::Handle<v8::Value> element = v8::Null(isolate);
  v8::Handle<v8::Object> policy_obj = v8::Object::New(isolate);

#if 0
  blink::LocalFrame* core_frame = blink::toWebLocalFrameImpl(frame)->frame();
  if (core_frame->deprecatedLocalOwner()) {
    element = blink::toV8((blink::HTMLElement*)core_frame->deprecatedLocalOwner(),
                            frame->mainWorldScriptContext()->Global(),
                            frame->mainWorldScriptContext()->GetIsolate());
  }
#endif
  v8::LocalVector<v8::Value> arguments(isolate);
  arguments.push_back(element);
  arguments.push_back(v8_str(request.Url().GetString().Utf8().c_str()));
  arguments.push_back(policy_obj);
  if (base::FeatureList::IsEnabled(::features::kNWNewWin)) {
    content::RenderFrame* main_frame = content::RenderFrame::FromWebFrame(
                  rf->GetWebView()->MainFrame()->ToWebLocalFrame());
    auto frame_token = main_frame->GetWebFrame()->GetLocalFrameToken();
    std::string frame_token_string = frame_token.ToString();
    auto return_object = v8::String::NewFromUtf8(
						 isolate, frame_token_string.data(), v8::NewStringType::kNormal,
						 frame_token_string.size());
    arguments.push_back(return_object.ToLocalChecked());

    std::set<raw_ptr<ScriptContext, SetExperimental>> contexts(g_dispatcher->script_context_set().contexts());
    std::set<raw_ptr<ScriptContext, SetExperimental>>::iterator it = contexts.begin();
    while (it != contexts.end()) {
      ScriptContext* c = *it;
      extensions::ModuleSystem::NativesEnabledScope natives_enabled(c->module_system());
      if (new_win) {
        c->module_system()->CallModuleMethodSafe("nw.Window", "onNewWinPolicy", &arguments);
      } else {
        const char* req_context = nullptr;
        switch (request.GetRequestContext()) {
        case blink::mojom::RequestContextType::HYPERLINK:
          req_context = "hyperlink";
          break;
        case blink::mojom::RequestContextType::FRAME:
          req_context = "form";
          break;
        case blink::mojom::RequestContextType::LOCATION:
          req_context = "location";
          break;
        default:
          break;
        }
        if (req_context) {
          arguments.push_back(v8_str(req_context));
          c->module_system()->CallModuleMethodSafe("nw.Window",
                                                   "onNavigation", &arguments);
        }
      }
      it++;
    }
  } else {
    if (new_win) {
      script_context->module_system()->CallModuleMethodSafe("nw.Window",
                                                      "onNewWinPolicy", &arguments);
    } else {
      const char* req_context = nullptr;
      switch (request.GetRequestContext()) {
      case blink::mojom::RequestContextType::HYPERLINK:
        req_context = "hyperlink";
        break;
      case blink::mojom::RequestContextType::FRAME:
        req_context = "form";
        break;
      case blink::mojom::RequestContextType::LOCATION:
        req_context = "location";
        break;
      default:
        break;
      }
      if (req_context) {
        arguments.push_back(v8_str(req_context));
        script_context->module_system()->CallModuleMethodSafe("nw.Window",
                                                              "onNavigation", &arguments);
      }
    }
  }

  std::unique_ptr<content::V8ValueConverter> converter(content::V8ValueConverter::Create());
  v8::Local<v8::Value> manifest_v8 = policy_obj->Get(v8_context, v8_str("manifest")).ToLocalChecked();
  std::unique_ptr<base::Value> manifest_val(converter->FromV8Value(manifest_v8, v8_context));
  std::string manifest_str;
  if (manifest_val.get() && base::JSONWriter::Write(*manifest_val, &manifest_str)) {
    *manifest = blink::WebString::FromUtf8(manifest_str.c_str());
  }

  v8::Local<v8::Value> val = policy_obj->Get(v8_context, v8_str("val")).ToLocalChecked();
  if (!val->IsString())
    return;
  v8::String::Utf8Value policy_str(isolate, val);
  if (!strcmp(*policy_str, "ignore"))
    *policy = blink::kWebNavigationPolicyIgnore;
  else if (!strcmp(*policy_str, "download"))
    *policy = blink::kWebNavigationPolicyDownload;
  else if (!strcmp(*policy_str, "current"))
    *policy = blink::kWebNavigationPolicyCurrentTab;
  else if (!strcmp(*policy_str, "new-window"))
    *policy = blink::kWebNavigationPolicyNewWindow;
  else if (!strcmp(*policy_str, "new-popup"))
    *policy = blink::kWebNavigationPolicyNewPopup;
}

void ExtensionDispatcherCreated(extensions::Dispatcher* dispatcher) {
  g_dispatcher = dispatcher;
}

void OnRenderProcessShutdownHook(extensions::ScriptContext* context) {
  v8::HandleScope handle_scope(v8::Isolate::GetCurrent());
  v8::MicrotasksScope microtasks(v8::Isolate::GetCurrent(),
				 context->v8_context()->GetMicrotaskQueue(),
				 v8::MicrotasksScope::kDoNotRunMicrotasks);
  blink::ScriptForbiddenScope::AllowUserAgentScript script;
  void* env = g_get_current_env_fn(context->v8_context());
  if (env && g_is_node_initialized_fn()) {
    g_emit_exit_fn(env);
    g_run_at_exit_fn(env);
  }
}

} // namespace nw
