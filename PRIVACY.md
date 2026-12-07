# PocketFG Privacy Information

Last updated: December 7, 2026.

## Screen capture

PocketFG processes captured display frames to provide
frame generation and image enhancement.

Capture methods include Android MediaProjection,
Shizuku and root-assisted capture.

Depending on the selected capture method, PocketFG
may have access to sensitive content displayed on
the device.

## Permissions

- Screen capture: used for frame generation.
- Overlay permission: displays processed frames
  and session controls.
- Accessibility service: forwards touch input
  and supports overlay functionality.
- Shizuku or root access: enables privileged
  capture methods.
- Notifications: displays foreground session status.
- Internet permission: declared in the application
  manifest.

## User-supplied software

PocketFG processes the user's selected Lossless.dll
locally to prepare shader resources.

Extracted shader resources are retained in private
application storage. These proprietary resources
should not be redistributed without authorization.

## Local data

Application preferences, selected application
information, shader caches, benchmark results
and diagnostic logs may be stored on the device.

## Crash reports and diagnostics

PocketFG records diagnostic logs and crash reports
locally.

Reports may include device model, Android version,
hardware information, timestamps, stack traces
and application diagnostic information.

Users can manually export diagnostic reports
through Android's share interface.

Review diagnostic files before sharing them publicly.

The reviewed crash reporting implementation does
not automatically submit reports to a remote server.

## Data removal

Users can remove PocketFG's locally stored data
through Android's application storage settings.

Clearing application data also removes saved
configuration and shader caches.

## Contact

Questions and privacy concerns can be submitted at:

https://github.com/migueltltp/PocketFG/issues

Do not include sensitive personal information or
proprietary shader files in public issue reports.

## Source code

https://github.com/migueltltp/PocketFG
