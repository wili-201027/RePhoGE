# RePhoGE Widget Runtime

Project-facing interfaces are HTML, CSS and JavaScript documents stored as
.widget files. The engine runtime loads the file sections into WidgetDocument
and sends them to an injected IWidgetBackend provider.

The versioned file is UTF-8 and stores byte-counted HTML, CSS and JS sections:

    RePhoGE-Widget 1
    HTML <byte-count>
    <exact HTML bytes>
    CSS <byte-count>
    <exact CSS bytes>
    JS <byte-count>
    <exact JavaScript bytes>

Each section is limited to 16 MiB. Loading only parses content; script execution
is delegated to the browser provider. Never expose raw engine pointers to JS.
WidgetRuntime offers generation-safe widget handles, visibility, bounds,
named data binding, named events and RGBA8 frame retrieval.

The C# editor previews with WebView2. Runtime providers can be built for
WebView2 (Windows), WebKitGTK (Linux), WKWebView (Apple platforms) or CEF.
This commit defines the runtime interface, codec and designer; it does not
bundle a production offscreen provider or Vulkan composition pass. Widgets
remain unavailable until a provider is explicitly registered.

The component palette includes Canvas Panel, Wrap Box, Input, Image, Border,
Spacing, List Box, Button, Text, Scroll Box, Grid and Progress Bar.
