# Railway timetable simulator

First try: delay a train on a single-track line and watch at the passing loop. Later grow into platforms, recovery and replay.

fixtures/line.json describes a single-track railway with a central passing loop and two opposing services, including the 08:10.

## Build

Needs a C compiler, make and the GTK 3 development files.

```sh
make            # builds build/railsim and build/railview
make test       # simulator, picture and command-line checks
make test-gui   # types a hold into the live viewer on a throwaway Xvfb display; needs xdotool
```

## Hold a train and see who waits

Both services in the fixture leave at 08:10, A1 from Alder and W2 from West End, so a hold names the service:

```sh
build/railsim fixtures/line.json --hold A1=6
```

```
W2  West End → Alder, booked 08:10
    West End   dep 08:10
    Mill Loop  arr 08:16  dep 08:22  waits 6 min for A1
    Alder      arr 08:28, 6 min late

Outcome
  A1 is held 6 min at Alder, from its booked 08:10 until 08:16.
  W2 waits 6 min at Mill Loop (08:16–08:22) for A1 to clear the Alder–Mill Loop section.
```

When the cause of a wait changes part-way, the outcome gives each part. With A1 held 20 minutes it is still standing on Alder's only track when W2 reaches the loop:

```
  W2 waits 20 min at Mill Loop (08:16–08:36): 14 min blocked behind A1 in Alder, then 6 min waiting for A1 to clear the Alder–Mill Loop section.
```

A departure time works in place of the name when only one service leaves then. `railsim` exits 3 if the trains deadlock.

To watch it happen:

```sh
build/railview fixtures/line.json
```

Type a number of minutes into a service's Hold box and the run starts again with that hold. Play, Restart, the time slider and Speed control the clock, and Ctrl+Q closes the window.

The top of the window shows the track with the trains on it. A red dot ahead of a train means it is held or waiting. A train kept waiting for another has the message to pass on written beside it: who it waits for and how long it stands, then when it was booked away, when it gets away, and how late that is, as in "W2 waits for A1 15 min: booked 08:16, away 08:36, +20 late". Standing time and lateness are separate figures; they differ when the train was already late on reaching the station.

Below is the time–distance graph, with each line tagged with its service name:

- The pale dashed line is the booked path. It never moves, so it shows what the timetable promised.
- The solid line is the run with holds. It lies on the dashed line while the train is on time and stands clear of it once the train is late.
- A pale stripe along a station's line marks time lost there. Where a train waits, the same message as on the track is written near the stripe, wherever it hides least of the lines. At the destination the stripe runs from the booked arrival to the real one and is labelled with the delay, such as "6 min late", with the real arrival time beside it.

`build/railview fixtures/line.json --hold A1=6 --at 08:19 --snapshot loop.png` writes the picture for one moment to a file without opening a window.

## How trains move

- Stations are taken in km order. The track between each neighbouring pair is one section, takes `minutes_per_section` to run, and holds one train at a time.
- A station holds one train unless it sets `passing_tracks`. That includes the two ends of the line, so opposing trains can only pass at a loop.
- A train leaves a station as soon as the section ahead is empty and a track is free at the next station, which it reserves. When two trains want the same section, the one that has been ready longer goes first, then the one listed first in the file.
- A train is in service from its booked departure until it reaches its destination. A hold keeps it on its origin track for that many minutes after its booked departure.
- All departure times are on the same day, so a 00:05 is earlier than a 23:50.
