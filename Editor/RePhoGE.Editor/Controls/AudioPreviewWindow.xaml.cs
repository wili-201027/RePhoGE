using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Threading;

namespace RePhoGE.Editor.Controls;

public partial class AudioPreviewWindow : Window
{
    private readonly DispatcherTimer _positionTimer = new() { Interval = TimeSpan.FromMilliseconds(150) };
    private bool _updatingPosition;

    public AudioPreviewWindow(string path)
    {
        InitializeComponent();
        Title = $"MP3 Preview - {Path.GetFileName(path)}";
        AudioTitle.Text = Path.GetFileName(path);
        AudioPath.Text = path;
        AudioPlayer.Source = new Uri(Path.GetFullPath(path));
        _positionTimer.Tick += (_, _) => UpdatePosition();
        _positionTimer.Start();
        Closed += (_, _) =>
        {
            _positionTimer.Stop();
            AudioPlayer.Stop();
        };
    }

    private void UpdatePosition()
    {
        if (!AudioPlayer.NaturalDuration.HasTimeSpan || _updatingPosition)
        {
            return;
        }

        _updatingPosition = true;
        PositionSlider.Maximum = Math.Max(1, AudioPlayer.NaturalDuration.TimeSpan.TotalSeconds);
        PositionSlider.Value = Math.Clamp(AudioPlayer.Position.TotalSeconds, 0, PositionSlider.Maximum);
        _updatingPosition = false;
        PlaybackStatus.Text =
            $"{FormatTime(AudioPlayer.Position)} / {FormatTime(AudioPlayer.NaturalDuration.TimeSpan)}";
    }

    private void AudioPlayer_OnMediaOpened(object sender, RoutedEventArgs e)
    {
        UpdatePosition();
        PlaybackStatus.Text = $"Loaded · {FormatTime(AudioPlayer.NaturalDuration.TimeSpan)}";
    }

    private void AudioPlayer_OnMediaFailed(object sender, ExceptionRoutedEventArgs e)
    {
        PlaybackStatus.Text = $"Could not decode audio: {e.ErrorException.Message}";
    }

    private void PositionSlider_OnValueChanged(object sender, RoutedPropertyChangedEventArgs<double> e)
    {
        if (!_updatingPosition && AudioPlayer.NaturalDuration.HasTimeSpan)
        {
            AudioPlayer.Position = TimeSpan.FromSeconds(e.NewValue);
        }
    }

    private void Play_OnClick(object sender, RoutedEventArgs e)
    {
        AudioPlayer.Play();
        PlaybackStatus.Text = "Playing";
    }

    private void Pause_OnClick(object sender, RoutedEventArgs e)
    {
        AudioPlayer.Pause();
        PlaybackStatus.Text = "Paused";
    }

    private void Stop_OnClick(object sender, RoutedEventArgs e)
    {
        AudioPlayer.Stop();
        PlaybackStatus.Text = "Stopped";
    }

    private static string FormatTime(TimeSpan time) =>
        $"{(int)time.TotalMinutes:00}:{time.Seconds:00}";
}
