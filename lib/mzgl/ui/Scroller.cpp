
#include "Scroller.h"
#include <algorithm>
#include <cmath>

#include "mzgl_platform.h"

namespace {
	// scrollbar pill geometry
	constexpr float kScrollbarWidth		   = 10.f;
	constexpr float kScrollbarGrabbedExtra = 6.f; // how much fatter the pill gets when grabbed
	constexpr float kScrollbarMinGrabH	   = 40.f; // desktop: keep the pill big enough to hit in long lists

	// sits over the scrollbar pill and reports drags, in its parent's (the Scroller's) space
	class ScrollbarGrabber : public Layer {
	public:
		std::function<void(float)> grabbed, dragged;
		std::function<void()> released;
		ScrollbarGrabber(Graphics &g)
			: Layer(g, "scrollbar grabber") {
			interactive = true;
		}
		bool touchDown(float x, float y, int id) override {
			if (touchId != -1) return true;
			touchId = id;
			grabbed(y);
			return true;
		}
		void touchMoved(float x, float y, int id) override {
			if (id == touchId) dragged(y);
		}
		void touchUp(float x, float y, int id) override {
			if (id != touchId) return;
			touchId = -1;
			released();
		}

	private:
		int touchId = -1;
	};

	// UIKit "Normal" deceleration: 0.998 per ms.
	constexpr float kDecelerationPerMs = 0.998f;
	// Rubber-band constant. Higher = stronger resistance / lower asymptote (max overshoot = dim/c).
	// Apple's reported value is 0.55 (asymptote ~1.82 viewport). Bumped for tighter feel.
	constexpr float kRubberBandC = 3.0f;
	// Spring (critically damped: c = 2*sqrt(k)).
	constexpr float kSpringK = 250.0f;
	constexpr float kSpringC = 31.62f;
	// Velocity sample window for fling.
	constexpr double kVelocityWindow = 0.1;
	// On release, last sample must be within this to fling.
	constexpr double kFlingMaxSampleAge = 0.05;
	// Per-frame dt clamp (avoid huge steps after stalls).
	constexpr double kMaxDt = 1.0 / 30.0;

	// Apple rubber-band: content offset given finger overshoot past edge.
	// y = F * dim / (F * c + dim)  — at F=0 maps 1:1, asymptotes to dim/c.
	float rubberBandOffset(float fingerOvershoot, float dim) {
		if (dim <= 0.f) return 0.f;
		return fingerOvershoot * dim / (fingerOvershoot * kRubberBandC + dim);
	}
} // namespace

Scroller::Scroller(Graphics &g)
	: Layer(g) {
	interactive = true;
	content		= new Layer(g, "content");
	addChild(content);
	clipToBounds = true;

	if (scrollbarIsGrabbable()) {
		auto *grabber	 = new ScrollbarGrabber(g);
		grabber->visible = false;
		// touch coords arrive in our local space; the pill maths is in our parent's
		grabber->grabbed = [this](float ty) {
			Rectf r;
			if (!getScrollbarRect(r)) return;
			scrollbarGrabbed	= true;
			scrollbarGrabOffset = ty + y - r.y;
			scrolling			= false;
			revealSettling		= false;
			contentVelocity.y	= 0.f;
			velocitySamples.clear();
		};
		grabber->dragged = [this](float ty) {
			if (scrollbarGrabbed) dragScrollbarTo(ty + y);
		};
		grabber->released = [this] { scrollbarGrabbed = false; };
		scrollbarGrabber  = grabber;
		addChild(grabber);
	}
}

void Scroller::setPullToRevealHeader(Layer *header, float headerHeight) {
	if (revealHeader && revealHeader != header) {
		removeChild(revealHeader);
		delete revealHeader;
	}
	revealHeader	   = header;
	revealHeaderHeight = headerHeight;
	revealPinned	   = false;
	revealSettling	   = false;
	revealAmt		   = 0.f;
	if (revealHeader) {
		revealHeader->visible = false;
		// added last → hit-tested first (reverse child order) and, for plain
		// Scrollers, drawn on top. Owned by the Layer child list from here.
		addChild(revealHeader);
	}
}

void Scroller::setRevealPinned(bool pinned) {
	if (!revealHeader || pinned == revealPinned) return;
	revealPinned   = pinned;
	revealSettling = true; // animate content->y to the new top limit
	if (pinned) {
		if (onRevealPinned) onRevealPinned();
	} else {
		if (onRevealUnpinned) onRevealUnpinned();
	}
}

void Scroller::updateReveal() {
	if (!revealHeader) return;
	revealAmt = revealPinned ? revealHeaderHeight : std::clamp(content->y, 0.f, revealHeaderHeight);
	// position in scroller-local space: slides down from just above the top
	revealHeader->set(0.f, revealAmt - revealHeaderHeight, width, revealHeaderHeight);
	revealHeader->visible = revealAmt > 0.5f;
}

void Scroller::drawRevealHeader() {
	// For subclasses (e.g. ScrollingList) whose custom drawSelfAndChildren does
	// not traverse children — draw the header child explicitly. Plain Scrollers
	// draw it via the normal child traversal instead.
	if (!revealHeader) return;
	updateReveal();
	if (!revealHeader->visible) return;
	ScopedTranslate t(g, x, y);
	revealHeader->draw();
}
void Scroller::contentUpdated() {
	if (!contentHeightExplicitlySet) {
		Layer *lastVisibleChild = nullptr;
		for (int i = 0; i < content->getNumChildren(); i++) {
			Layer *c = content->getChild(i);
			if (c->visible) {
				lastVisibleChild = c;
			}
		}
		if (lastVisibleChild != nullptr) {
			content->height = lastVisibleChild->bottom();
		}
	}
}
void Scroller::addContent(Layer *layer) {
	content->addChild(layer);
	if (!contentHeightExplicitlySet) {
		content->height = std::max(content->height, layer->bottom());
	}
}

void Scroller::clear() {
	content->clear();
	content->height = 0;
}

void Scroller::onUpdate() {
	double dt = std::clamp(static_cast<double>(g.frameDelta), 0.0, kMaxDt);

	updateScrollbarGrabber();
	if (scrollbarGrabbed) {
		scrollbarGrabAmt	 = std::min(1.0f, scrollbarGrabAmt + 0.2f);
		scrollbarActivityAmt = std::min(1.0f, scrollbarActivityAmt + 0.1f);
		return;
	}
	scrollbarGrabAmt = std::max(0.f, scrollbarGrabAmt - 0.1f);

	if (scrolling) {
		scrollbarActivityAmt = std::min(1.0f, scrollbarActivityAmt + 0.1f);
		return;
	}

	// pull-to-reveal: after pin/unpin, spring content->y to the new top limit.
	// (A plain over-scroll spring only engages outside [minY,maxY]; a partial
	// pull that pins lands *inside* the range, so it needs an explicit snap.)
	if (revealSettling) {
		float target = topLimit();
		float disp	 = content->y - target;
		contentVelocity.y += (-kSpringK * disp - kSpringC * contentVelocity.y) * static_cast<float>(dt);
		content->y += contentVelocity.y * static_cast<float>(dt);
		if (std::abs(disp) < 0.5f && std::abs(contentVelocity.y) < 1.0f) {
			content->y		  = target;
			contentVelocity.y = 0.f;
			revealSettling	  = false;
		}
		return;
	}

	// allowed range for content->y (top-anchored).
	float maxY = topLimit();
	float minY = (content->height > height) ? (height - content->height) : 0.f;

	bool overTop = content->y > maxY;
	bool overBot = content->y < minY;

	if (overTop || overBot) {
		float target = overTop ? maxY : minY;
		float disp	 = content->y - target;
		// critically damped spring
		contentVelocity.y += (-kSpringK * disp - kSpringC * contentVelocity.y) * static_cast<float>(dt);
		content->y += contentVelocity.y * static_cast<float>(dt);
		if (std::abs(disp) < 0.5f && std::abs(contentVelocity.y) < 1.0f) {
			content->y		  = target;
			contentVelocity.y = 0.f;
		}
	} else {
		contentVelocity.y *= std::pow(kDecelerationPerMs, static_cast<float>(dt * 1000.0));
		content->y += contentVelocity.y * static_cast<float>(dt);
		if (std::abs(contentVelocity.y) < 1.0f) {
			contentVelocity.y = 0.f;
		}
	}

	if (std::abs(contentVelocity.y) < 1.0f) {
		scrollbarActivityAmt -= 0.1f;
		if (scrollbarActivityAmt < 0.f) scrollbarActivityAmt = 0.f;
	}
}

void Scroller::draw() {
	if (color.a == 0) return;
	g.setColor(color);
	g.drawRect(*this);
}

void Scroller::drawSelfAndChildren() {
	if (!visible) return;
	if (revealHeader) updateReveal(); // position the header child before it's drawn
	Layer::drawSelfAndChildren(); // draws content + the header child (clipped to bounds)
	if (drawingScrollbar) {
		drawScrollbar();
	}
}
bool Scroller::scrollbarIsGrabbable() {
#if MZGL_IOS || MZGL_ANDROID
	return false;
#else
	return true;
#endif
}

bool Scroller::getScrollbarRect(Rectf &r) const {
	if (content->height <= height) return false;

	float a = content->y / (height - content->height);
	//mapf(content->y, 0, height - content->height, 0, 1);
	float squash = 1;
	if (a > 1) {
		squash = 2 - a;
		a	   = 1;
	} else if (a < 0) {
		squash = 1 + a;
		a	   = 0;
	}

	if (squash < 1) {
		squash = 1 + tanh(squash - 1) * 0.5f;
	}

	float padding = kScrollbarWidth;
	float track	  = height - padding * 2;

	float h = track * (height / content->height);
	if (scrollbarIsGrabbable()) h = std::min(track, std::max(h, kScrollbarMinGrabH));
	h *= squash;
	float yy = y + padding + (track - h) * a;

	// fattens about its centre line when grabbed
	float w = kScrollbarWidth + kScrollbarGrabbedExtra * scrollbarGrabAmt;
	r.set(x + width - padding * 1.5f - w * 0.5f, yy, w, h);
	return true;
}

void Scroller::updateScrollbarGrabber() {
	if (!scrollbarGrabber) return;
	Rectf r;
	bool show = drawingScrollbar && getScrollbarRect(r);
	// while grabbed leave it be - the touch is focused on it
	if (scrollbarGrabbed) return;
	scrollbarGrabber->visible = show;
	if (!show) return;
	// generous: from a little left of the pill out to our right edge.
	// (the pill rect is in our parent's space, children live in ours)
	const float slop = 8.f;
	float left		 = r.x - slop - x;
	scrollbarGrabber->set(left, r.y - slop - y, width - left, r.height + slop * 2);
}

void Scroller::dragScrollbarTo(float touchY) {
	Rectf r;
	if (!getScrollbarRect(r)) return;
	float padding = kScrollbarWidth;
	float travel  = height - padding * 2 - r.height;
	float a		  = travel > 0.f ? (touchY - scrollbarGrabOffset - (y + padding)) / travel : 0.f;
	a			  = std::clamp(a, 0.f, 1.f);
	// no rubber band here - the pill stops dead at the ends of its track
	content->y		  = std::min(topLimit(), a * (height - content->height));
	contentVelocity.y = 0.f;
}

void Scroller::drawScrollbar() {
	Rectf r;
	if (!getScrollbarRect(r)) return;
	g.fill();
	ScopedAlphaBlend scpA(g, true);
	float alpha = scrollbarDims ? 0.1f + 0.15f * scrollbarActivityAmt : 0.25f;
	alpha += 0.25f * scrollbarGrabAmt;
	g.setColor(1, 1, 1, alpha);
	g.drawRoundedRect(r, r.width / 2);
}

void Scroller::touchOver(float x, float y) {
}

void Scroller::touchUp(float x, float y, int id) {
	scrolling		  = false;
	contentVelocity.y = 0.f;

	double now = g.currFrameTime;
	// drop samples outside fling window
	while (!velocitySamples.empty() && now - velocitySamples.front().first > kVelocityWindow) {
		velocitySamples.pop_front();
	}
	if (velocitySamples.size() >= 2) {
		const auto &front = velocitySamples.front();
		const auto &back  = velocitySamples.back();
		double sampleDt	  = back.first - front.first;
		// last move must be recent — finger paused → no fling
		if (sampleDt > 0.001 && now - back.first < kFlingMaxSampleAge) {
			contentVelocity.y = static_cast<float>((back.second - front.second) / sampleDt);
		}
	}
	velocitySamples.clear();

	// pull-to-reveal: pinned it open if pulled far enough, else it springs back.
	if (revealHeader && !revealPinned && content->y >= revealHeaderHeight * 0.5f) {
		setRevealPinned(true);
	}
}

void Scroller::touchMoved(float x, float y, int id) {
	if (!scrolling) return;

	float maxY = topLimit();
	float minY = (content->height > height) ? (height - content->height) : 0.f;

	// raw position if no rubber band (finger 1:1).
	float rawY = dragAnchorContentY + (y - dragAnchorTouchY);

	if (rawY > maxY) {
		content->y = maxY + rubberBandOffset(rawY - maxY, height);
	} else if (rawY < minY) {
		content->y = minY - rubberBandOffset(minY - rawY, height);
	} else {
		content->y = rawY;
	}

	double now = g.currFrameTime;
	velocitySamples.push_back({now, content->y});
	while (!velocitySamples.empty() && now - velocitySamples.front().first > kVelocityWindow) {
		velocitySamples.pop_front();
	}

	lastTouch = glm::vec2(x, y);
}

bool Scroller::touchDown(float x, float y, int id) {
	// (A touch on the revealed header is handled by the header child itself —
	// it's added last so the layer system routes touches to it first.)
	revealSettling = false; // user grabbed the list — cancel any pin/unpin snap

	if (inside(x, y)) {
		// scroll-to-dismiss: touching the list body drops the keyboard while
		// leaving the search bar pinned with its text (iOS Messages/Safari feel).
		if (g.textInputReceiver != nullptr) g.hideKeyboard();
		// If the header has nothing worth keeping (empty search), un-pin so it
		// scrolls out of view with the list instead of staying stuck at the top.
		if (revealPinned && revealCollapseOnScroll && revealCollapseOnScroll()) {
			revealPinned = false; // no settle spring — let it track the scroll and ease off
			if (onRevealUnpinned) onRevealUnpinned();
		}
		lastTouch		  = glm::vec2(x, y);
		scrolling		  = true;
		contentVelocity.y = 0.f;
		// anchor for rubber-band drag mapping
		dragAnchorContentY = content->y;
		dragAnchorTouchY   = y;
		velocitySamples.clear();
		velocitySamples.push_back({g.currFrameTime, content->y});
		return true;
	} else {
		return false;
	}
}

void Scroller::setContentHeight(float contentHeight) {
	this->content->height	   = contentHeight;
	contentHeightExplicitlySet = true;
}
bool Scroller::mouseScrolled(float x, float y, float scrollX, float scrollY) {
	// nothing to scroll and nothing to reveal → ignore
	if (content->height <= height && !revealHeader) {
		return true;
	}
	// Direct position update — trackpad/wheel deltas already encode finger motion + OS momentum.
	// Accumulating into velocity caused trailing decay even when fingers rested motionless.
	contentVelocity.y = 0.f;
	// Scrolling down the list takes over from any pin/unpin snap, as a finger landing
	// does in touchDown. Without this the snap keeps hauling the list back to the top
	// for as long as the wheel is turning.
	if (scrollY < 0.f) revealSettling = false;

	// A wheel/trackpad has no discrete release event, so (unlike touch) it can't
	// rely on touchUp to pin the reveal header. Let it scroll straight into the
	// reveal zone (ceiling = fully-open header), then pin/unpin as the offset
	// crosses the same half-header threshold touchUp uses. The resting position
	// is still governed by onUpdate via topLimit(): unpinned springs back to 0.
	float maxY = revealHeader ? revealHeaderHeight : topLimit();
	float minY = (content->height > height) ? (height - content->height) : 0.f;

	float rawY = content->y + scrollY * 8.f;

	if (rawY > maxY) {
		content->y = maxY + rubberBandOffset(rawY - maxY, height);
	} else if (rawY < minY) {
		content->y = minY - rubberBandOffset(minY - rawY, height);
	} else {
		content->y = rawY;
	}

	if (revealHeader) {
		float threshold = revealHeaderHeight * 0.5f;
		if (!revealPinned && content->y >= threshold) {
			setRevealPinned(true);
		} else if (revealPinned && content->y < threshold && revealCollapseOnScroll && revealCollapseOnScroll()) {
			// Nothing worth keeping in the header: let it ride off with the content, as
			// touchDown does. No settle spring - that would snap the list back to the top.
			revealPinned   = false;
			revealSettling = false;
			if (g.textInputReceiver != nullptr) g.hideKeyboard();
			if (onRevealUnpinned) onRevealUnpinned();
		}
	}
	return true;
}
