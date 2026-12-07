using System.Globalization;
using System.IO;
using System.Windows;
using Microsoft.Win32;
using RePhoGE.Editor.Services;

namespace RePhoGE.Editor.Controls;

public partial class ScriptingBridgeWindow : Window
{
    private ScriptingRuntime? _runtime;

    public ScriptingBridgeWindow()
    {
        InitializeComponent();
        NativeLibraryPath.Text = FindDefaultLibrary();
        Closed += (_, _) => _runtime?.Dispose();
    }

    private void BrowseLibrary_OnClick(object sender, RoutedEventArgs e)
    {
        var dialog = new OpenFileDialog
        {
            Title = "Select the RePhoGE scripting module",
            Filter = "RePhoGE scripting module (rephoge_scripting.dll)|rephoge_scripting.dll|Dynamic library (*.dll)|*.dll"
        };
        if (dialog.ShowDialog(this) == true)
        {
            NativeLibraryPath.Text = dialog.FileName;
        }
    }

    private void BrowseScript_OnClick(object sender, RoutedEventArgs e)
    {
        var dialog = new OpenFileDialog
        {
            Title = "Open a visual script",
            Filter = "RePhoGE visual script (*.vs)|*.vs|All files (*.*)|*.*",
            CheckFileExists = true
        };
        if (dialog.ShowDialog(this) == true)
        {
            ScriptPath.Text = dialog.FileName;
        }
    }

    private void Connect_OnClick(object sender, RoutedEventArgs e)
    {
        try
        {
            var candidate = new ScriptingRuntime(NativeLibraryPath.Text);
            _runtime?.Dispose();
            _runtime = candidate;
            Status.Text = "Connected to the native visual-script runtime. Load a .vs file to begin.";
        }
        catch (Exception exception) when (
            exception is ArgumentException or DllNotFoundException or EntryPointNotFoundException or
                BadImageFormatException or InvalidOperationException or FileNotFoundException)
        {
            Status.Text = exception.Message;
        }
    }

    private void LoadScript_OnClick(object sender, RoutedEventArgs e) =>
        RunBridgeAction(() =>
        {
            RequireRuntime().LoadScript(ScriptPath.Text);
            Status.Text = "Script loaded.";
        });

    private void FireEvent_OnClick(object sender, RoutedEventArgs e) =>
        RunBridgeAction(() =>
        {
            RequireRuntime().FireEvent(EventName.Text);
            Status.Text = $"Fired event {EventName.Text}.";
        });

    private void Update_OnClick(object sender, RoutedEventArgs e) =>
        RunBridgeAction(() =>
        {
            RequireRuntime().Update(1.0 / 60.0);
            Status.Text = "Updated script by 1/60 s.";
        });

    private void GetVariable_OnClick(object sender, RoutedEventArgs e) =>
        RunBridgeAction(() =>
        {
            double value = RequireRuntime().GetVariable(VariableName.Text);
            VariableValue.Text = value.ToString("R", CultureInfo.InvariantCulture);
            Status.Text = $"Read {VariableName.Text} = {VariableValue.Text}";
        });

    private void SetVariable_OnClick(object sender, RoutedEventArgs e) =>
        RunBridgeAction(() =>
        {
            if (!double.TryParse(
                    VariableValue.Text,
                    NumberStyles.Float,
                    CultureInfo.InvariantCulture,
                    out double value))
            {
                throw new ArgumentException("Enter a numeric variable value.");
            }

            RequireRuntime().SetVariable(VariableName.Text, value);
            Status.Text = $"Set {VariableName.Text} = {VariableValue.Text}";
        });

    private ScriptingRuntime RequireRuntime() =>
        _runtime ?? throw new InvalidOperationException("Connect to the native scripting module first.");

    private void RunBridgeAction(Action action)
    {
        try
        {
            action();
        }
        catch (Exception exception) when (
            exception is ArgumentException or InvalidOperationException or ObjectDisposedException)
        {
            Status.Text = exception.Message;
        }
    }

    private static string FindDefaultLibrary()
    {
        var configured = Environment.GetEnvironmentVariable("REPHOGE_SCRIPTING_LIBRARY");
        if (!string.IsNullOrWhiteSpace(configured))
        {
            return configured;
        }

        foreach (var start in new[] { AppContext.BaseDirectory, Environment.CurrentDirectory })
        {
            var directory = new DirectoryInfo(start);
            while (directory is not null)
            {
                var candidate = Path.Combine(directory.FullName, "build", "modules", "rephoge_scripting.dll");
                if (File.Exists(candidate))
                {
                    return candidate;
                }

                directory = directory.Parent;
            }
        }

        return "rephoge_scripting.dll";
    }
}
