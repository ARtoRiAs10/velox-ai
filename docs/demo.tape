# Velox-AI terminal demo (offline, no API keys or network required).
# Record from the repository root with: vhs docs/demo.tape
#
# The demo script builds the release binary at startup; build it before
# recording so the GIF opens directly on the four gateway moments.

Output docs/demo.gif

Set Shell "bash"
Set FontFamily "DejaVu Sans Mono"
Set FontSize 16
Set Width 1280
Set Height 620
Set Padding 20
Set Margin 16
Set MarginFill "#0b0e14"
Set BorderRadius 10
Set WindowBar "Colorful"
Set WindowBarSize 36
Set Theme "Catppuccin Mocha"
Set Framerate 30
Set TypingSpeed 35ms
Set PlaybackSpeed 1.0

Hide
Type "export VELOX_DEMO_SKIP_BUILD=1 VELOX_DEMO_PAUSE=2.2"
Enter
Type "clear"
Enter
Sleep 500ms
Show

Type "./demo/run_demo.sh"
Sleep 400ms
Enter
Sleep 12s
