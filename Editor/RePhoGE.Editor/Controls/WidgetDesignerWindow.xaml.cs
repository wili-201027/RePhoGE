using Microsoft.Win32;
using System.Collections.ObjectModel;
using System.IO;
using System.Text;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;

namespace RePhoGE.Editor.Controls;

public sealed record WidgetPaletteEntry(string Name,string Category,string Html,string Css,string Description);

public partial class WidgetDesignerWindow : Window
{
    private readonly ObservableCollection<WidgetPaletteEntry> _items =
    [
        new("Canvas Panel","Layout","<div class=\"rpge-canvas-panel\"></div>",".rpge-canvas-panel{position:relative;width:100%;height:100%;}","Root canvas for absolute-positioned children."),
        new("Wrap Box","Layout","<div class=\"rpge-wrap-box\"></div>",".rpge-wrap-box{display:flex;flex-wrap:wrap;gap:8px;}","Flows children into new rows or columns."),
        new("Input","Controls","<input class=\"rpge-input\" type=\"text\" placeholder=\"Enter text\">",".rpge-input{padding:8px;border:1px solid #53627a;border-radius:6px;background:#172235;color:#fff;}","Editable text field."),
        new("Image","Media","<img class=\"rpge-image\" src=\"\" alt=\"Image\">",".rpge-image{max-width:100%;height:auto;object-fit:contain;}","Responsive image."),
        new("Border","Layout","<div class=\"rpge-border\"></div>",".rpge-border{border:1px solid #53627a;border-radius:8px;}","Visual grouping border."),
        new("Spacing","Layout","<div class=\"rpge-spacing\" aria-hidden=\"true\"></div>",".rpge-spacing{flex:1 1 auto;min-width:8px;min-height:8px;}","Flexible spacer."),
        new("List Box","Controls","<ul class=\"rpge-list-box\"><li>Item</li></ul>",".rpge-list-box{list-style:none;padding:0;margin:0;display:grid;gap:4px;}","List container."),
        new("Button","Controls","<button class=\"rpge-button\" type=\"button\">Button</button>",".rpge-button{padding:9px 14px;border:0;border-radius:6px;background:#286bba;color:white;cursor:pointer;}","Accessible interactive button."),
        new("Text","Content","<span class=\"rpge-text\">Text</span>",".rpge-text{color:#eaf1fa;}","Text label."),
        new("Scroll Box","Layout","<div class=\"rpge-scroll-box\"></div>",".rpge-scroll-box{overflow:auto;overscroll-behavior:contain;}","Independent scrolling region."),
        new("Grid","Layout","<div class=\"rpge-grid\"></div>",".rpge-grid{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:8px;}","Responsive grid layout."),
        new("Progress Bar","Controls","<progress class=\"rpge-progress\" max=\"100\" value=\"50\"></progress>",".rpge-progress{width:100%;accent-color:#36c995;}","Accessible progress indicator.")
    ];
    private Point _dragStart;

    public WidgetDesignerWindow()
    {
        InitializeComponent();
        Palette.ItemsSource = _items;
        Palette.SelectedIndex = 0;
        HtmlEditor.Text = "<main class=\"rpge-widget\"><h1>New Widget</h1></main>";
        CssEditor.Text = ":root{color-scheme:dark;font-family:system-ui,sans-serif;}body{margin:0;background:#111827;color:#eef4fc;}.rpge-widget{padding:24px;}";
        JavascriptEditor.Text = "window.addEventListener('DOMContentLoaded',()=>{document.documentElement.dataset.rpgeReady='true';});";
    }

    private async void Window_OnLoaded(object sender,RoutedEventArgs e)
    {
        try {
            await Preview.EnsureCoreWebView2Async();
            Preview.CoreWebView2.Settings.AreDefaultContextMenusEnabled=false;
            Preview.CoreWebView2.Settings.IsStatusBarEnabled=false;
            await RefreshPreviewAsync();
        } catch(Exception ex) { Status.Text="WebView2 unavailable: "+ex.Message; }
    }

    private void Palette_OnSelectionChanged(object sender,SelectionChangedEventArgs e)
    {
        if(Palette.SelectedItem is not WidgetPaletteEntry item)return;
        SelectedName.Text=item.Name;Description.Text=item.Description;
    }
    private void Palette_OnMouseDoubleClick(object sender,MouseButtonEventArgs e)=>InsertSelected();
    private void InsertSelected()
    {
        if(Palette.SelectedItem is not WidgetPaletteEntry item)return;
        HtmlEditor.AppendText(Environment.NewLine+item.Html+Environment.NewLine);
        CssEditor.AppendText(Environment.NewLine+item.Css+Environment.NewLine);
        Status.Text="Inserted "+item.Name;
    }
    private void Search_OnTextChanged(object sender,TextChangedEventArgs e)
    {
        if(Palette is null)return;
        var filter=SearchBox.Text.Trim();
        Palette.ItemsSource=string.IsNullOrEmpty(filter)?_items:_items.Where(x=>
          x.Name.Contains(filter,StringComparison.OrdinalIgnoreCase)||
          x.Category.Contains(filter,StringComparison.OrdinalIgnoreCase)).ToList();
    }
    protected override void OnPreviewMouseDown(MouseButtonEventArgs e)
    {
        _dragStart=e.GetPosition(Palette);
        base.OnPreviewMouseDown(e);
    }
    private void Palette_OnPreviewMouseMove(object sender,MouseEventArgs e)
    {
        if(e.LeftButton!=MouseButtonState.Pressed||Palette.SelectedItem is not WidgetPaletteEntry item)return;
        if((e.GetPosition(Palette)-_dragStart).Length<5)return;
        DragDrop.DoDragDrop(Palette,new DataObject("RePhoGE.WidgetComponent",item),DragDropEffects.Copy);
    }
    private void Editor_OnPreviewDragOver(object sender,DragEventArgs e)
    {
        e.Effects=e.Data.GetDataPresent("RePhoGE.WidgetComponent")?DragDropEffects.Copy:DragDropEffects.None;
        e.Handled=true;
    }
    private void HtmlEditor_OnDrop(object sender,DragEventArgs e)
    {
        if(e.Data.GetData("RePhoGE.WidgetComponent") is WidgetPaletteEntry item){
            HtmlEditor.AppendText(Environment.NewLine+item.Html+Environment.NewLine);
            CssEditor.AppendText(Environment.NewLine+item.Css+Environment.NewLine);
            SelectedName.Text=item.Name;Description.Text=item.Description;Status.Text="Added "+item.Name;
        }
    }
    private async void Refresh_OnClick(object sender,RoutedEventArgs e)=>await RefreshPreviewAsync();
    private async Task RefreshPreviewAsync()
    {
        await Preview.EnsureCoreWebView2Async();
        var css=CssEditor.Text.Replace("</style","<\\/style",StringComparison.OrdinalIgnoreCase);
        var js=JavascriptEditor.Text.Replace("</script","<\\/script",StringComparison.OrdinalIgnoreCase);
        var html="<!doctype html><html><head><meta charset=\"utf-8\"><meta name=\"viewport\" content=\"width=device-width,initial-scale=1\"><style>html,body{min-height:100%;}*{box-sizing:border-box;}"+css+"</style></head><body>"+HtmlEditor.Text+"<script>"+js+"</script></body></html>";
        Preview.NavigateToString(html);Status.Text="Preview updated";
    }
    private void ApplySize_OnClick(object sender,RoutedEventArgs e)
    {
        if(!int.TryParse(CanvasWidth.Text,out var w)||!int.TryParse(CanvasHeight.Text,out var h)||w<64||h<64||w>8192||h>8192){Status.Text="Dimensions must be 64–8192 px";return;}
        Preview.Width=w;Preview.Height=h;Preview.HorizontalAlignment=HorizontalAlignment.Center;Preview.VerticalAlignment=VerticalAlignment.Center;
        Status.Text=$"Canvas set to {w} × {h}";
    }
    private void Save_OnClick(object sender,RoutedEventArgs e)
    {
        var dialog=new SaveFileDialog{Title="Save RePhoGE widget",Filter="RePhoGE widget (*.widget)|*.widget",DefaultExt=".widget",AddExtension=true,FileName="NewWidget.widget"};
        if(dialog.ShowDialog(this)!=true)return;
        try{SaveDocument(dialog.FileName,HtmlEditor.Text,CssEditor.Text,JavascriptEditor.Text);Status.Text="Saved "+dialog.FileName;}
        catch(Exception ex)when(ex is IOException or UnauthorizedAccessException){Status.Text="Save failed: "+ex.Message;}
    }
    private void Load_OnClick(object sender,RoutedEventArgs e)
    {
        var dialog=new OpenFileDialog{Title="Open RePhoGE widget",Filter="RePhoGE widget (*.widget)|*.widget",CheckFileExists=true};
        if(dialog.ShowDialog(this)!=true)return;
        try{var d=LoadDocument(dialog.FileName);HtmlEditor.Text=d.Html;CssEditor.Text=d.Css;JavascriptEditor.Text=d.Js;Status.Text="Loaded "+dialog.FileName;_ = RefreshPreviewAsync();}
        catch(Exception ex)when(ex is IOException or InvalidDataException or UnauthorizedAccessException){Status.Text="Load failed: "+ex.Message;}
    }
    private static void SaveDocument(string path,string html,string css,string js)
    {
        using var s=File.Create(path);WriteUtf8(s,"RePhoGE-Widget 1\n");
        WriteSection(s,"HTML",html);WriteSection(s,"CSS",css);WriteSection(s,"JS",js);
    }
    private static void WriteUtf8(Stream s,string value){var bytes=Encoding.UTF8.GetBytes(value);s.Write(bytes);}
    private static void WriteSection(Stream s,string name,string value)
    {var bytes=Encoding.UTF8.GetBytes(value);WriteUtf8(s,$"{name} {bytes.Length}\n");s.Write(bytes);s.WriteByte((byte)'\n');}
    private sealed record Source(string Html,string Css,string Js);
    private static Source LoadDocument(string path)
    {
        using var s=File.OpenRead(path);
        if(ReadLine(s)!="RePhoGE-Widget 1")throw new InvalidDataException("Invalid widget header");
        return new Source(ReadSection(s,"HTML"),ReadSection(s,"CSS"),ReadSection(s,"JS"));
    }
    private static string ReadSection(Stream s,string expected)
    {
        var parts=ReadLine(s).Split(' ',StringSplitOptions.RemoveEmptyEntries);
        if(parts.Length!=2||parts[0]!=expected||!int.TryParse(parts[1],out var length)||length<0||length>16*1024*1024)throw new InvalidDataException("Invalid "+expected+" section");
        var bytes=new byte[length];s.ReadExactly(bytes);if(s.ReadByte()=='\r')s.ReadByte();return Encoding.UTF8.GetString(bytes);
    }
    private static string ReadLine(Stream s)
    {
        using var ms=new MemoryStream();int b;
        while((b=s.ReadByte())>=0&&b!='\n'){if(b!='\r')ms.WriteByte((byte)b);if(ms.Length>256)throw new InvalidDataException("Header too long");}
        if(b<0)throw new EndOfStreamException();return Encoding.ASCII.GetString(ms.ToArray());
    }
}