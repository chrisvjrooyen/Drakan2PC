# DLSS Frame Generation in Setup and in updates

NVIDIA's frame generation shipped in v0.1.107, but no player could use it: it needs NVIDIA's Streamline files, and
neither Setup nor an update downloaded them.

## The licences

`fetch_streamline_sdk.py` downloads NVIDIA's release under three licences. The headers are under the MIT licence. The
text for `nvngx_dlssg.dll` is word for word the NVIDIA RTX SDKs License that the DLSS box already asks for. The Reflex
SDK licence, which NVIDIA ships beside the DLLs, is new. A player who accepted DLSS earlier has not accepted that one, so
an update has to ask. Both texts can be read at the pinned tag before accepting, and match the ones in the download.

## Where the player is asked

| Way | Question |
| --- | --- |
| Setup with its pages, also over an older version | A second box on the NVIDIA DLSS page |
| **Download and rebuild** on the title screen (`/DRAKANUPDATE=1`, no pages) | One question before the update begins, only with a GeForce RTX 40 or newer, only once |
| Builder ZIP and **Rebuild Drakan** | One question in the build window, on the same cards |

The answer is `enableDlssFrameGeneration` in `build/build-options.json`. An update leaves all other remembered choices
alone. The new Setup runs the update, so the question already comes with the first update to this version.

The download is made by `Build-Drakan.ps1` before the compile. If it fails, the build goes on without it, says so at the
end, and the next build tries again. Files of the pinned version that are already there are not downloaded again.

## Found on the way

- **The download could not work on every PC.** On this one Python cannot complete the certificate chain of github.com
  ("unable to get issuer certificate"), while Windows can. `fetch_dlss_sdk.download`, which all three vendor downloads
  use, now falls back to the system's curl as `extras.py` does. The SHA-256 of the archive is checked as before.
- An interrupted download could leave half an SDK, which stops every later build with "is missing". The files are now
  unpacked beside their place and moved there at the end.
- **Automatic did nothing for such a player.** It only ever took FSR. In a build without AMD's files it now takes DLSS
  (`wantsDlss`), which still needs VSync and says so.
- NVIDIA has the DLLs only in the release archive (276 MB), not as single files as for DLSS.

## Checks

A test installer was made from the real script with its own id and registry key and stand-ins for the shipped tools, and
started as the game starts it:

| Case | Asked | Passed to the builder |
| --- | --- | --- |
| RTX 5080, first update, Yes (English, French) | yes | `-EnableDlssFrameGeneration` |
| The same, No (German) | yes | `-EnableDlssFrameGeneration:$false` |
| Answered before | no | nothing |
| NVIDIA's files already there | no | nothing |
| `/SUPPRESSMSGBOXES` | no | nothing, stays open for the next update |

The builder's side is in `test_build_drakan.py` (remembered answer, untouched choices, failed download, asked once, which
cards), with stand-ins for the download and the compile. The real download took 22 s with the Python that Setup installs;
all files match the ones frame generation was tested with. The renderer compiles with NVIDIA's files alone, with and
without DLSS upscaling.

Not checked: a card of the RTX 40 series, and an update started from the title screen of a published release (that needs
the next release).
