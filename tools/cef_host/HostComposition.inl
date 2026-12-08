        void Compose()
        {
            if (!output.Pending()) return;
            std::vector<View*> visible;
            bool complete = true, anyVisible = false;
            for (auto& [id, view] : views) if (!view->hidden && !view->closing) {
                anyVisible = true;
                if (!view->loaded || !view->reveal.Ready() || !view->surface.texture) {
                    complete = false;
                    continue;
                }
                visible.push_back(view.get());
            }
            if (!anyVisible) { output.NoViews(); return; }
            // A requested view can still be waiting for its reveal paint. Do
            // not publish an empty partial composition as its first frame.
            // Keep dirty work pending; the next paint will schedule it. Ready
            // siblings may still publish while another view loads or fails.
            if (visible.empty()) return;
            const auto now = FrameSchedule::Clock::now();
            const bool fresh = std::any_of(visible.begin(), visible.end(), [](auto* view) {
                return view->paintSerial != view->publishedPaintSerial;
            });
            const bool waiting = visible.size() > 1 && std::any_of(visible.begin(), visible.end(), [now](auto* view) {
                return view->paintSerial == view->publishedPaintSerial &&
                    now - view->lastPaint < 2 * FrameSchedule::period;
            });
            if (fresh && waiting && ScheduleFrame(true)) return;
            std::stable_sort(visible.begin(), visible.end(), [](auto* a, auto* b) { return a->order < b->order; });
            const float x = (static_cast<float>(width) - viewportWidth) * 0.5f;
            const float y = (static_cast<float>(height) - viewportHeight) * 0.5f;
            std::vector<Layer> layers;
            for (auto* view : visible) {
                layers.push_back({ &view->surface, x, y, static_cast<float>(viewportWidth), static_cast<float>(viewportHeight) });
                if (view->popupShown && view->popup.texture) {
                    const float scale = static_cast<float>(view->Scale());
                    layers.push_back({ &view->popup, x + view->popupRect.x * scale, y + view->popupRect.y * scale,
                        view->popupRect.width * scale, view->popupRect.height * scale });
                }
            }
            if (graphics.Publish(layers, width, height, epoch, complete)) {
                for (auto* view : visible) view->publishedPaintSerial = view->paintSerial;
                output.Published(FrameSchedule::Clock::now());
            } else output.Blocked(); // New paints replace surfaces; an ack wakes publication.
        }
