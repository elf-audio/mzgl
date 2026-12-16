#include "ScrollingList.h"
#include "log.h"
#include <algorithm>
#include <cctype>

using namespace std;

static bool containsCaseInsensitive(const std::string &haystack, const std::string &needle) {
	if (needle.empty()) return true;
	auto it = std::search(haystack.begin(), haystack.end(), needle.begin(), needle.end(), [](char a, char b) {
		return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
	});
	return it != haystack.end();
}

void ScrollingList::doLayout() {
	// A layout only resizes: the views stay. Remaking them all here ran every view's constructor
	// again on each layout (three when a folder opened: a song's view read the song three times,
	// and a folder of 3,000 files built 9,000 views).
	if (viewsMatchItems()) {
		relayoutViews();
	} else {
		updateItems();
	}

	vbo = nullptr;
	if (emptyMessageLayer) {
		emptyMessageLayer->position(0, 0);
		emptyMessageLayer->size(size());
	}
}

ScrollingList::ScrollingList(Graphics &g, float itemHeight)
	: Scroller(g)
	, itemHeight(itemHeight) {
	// default: case-insensitive substring match on the item's name. Override to
	// search other fields / your own datatype.
	searchMatches = [](const std::shared_ptr<ScrollingListItem> &item, const std::string &query) {
		return containsCaseInsensitive(item->name, query);
	};
}
std::shared_ptr<ScrollingListItem> ScrollingList::getItem(int index) {
	if (index < 0 || index >= items.size()) return nullptr;
	return items[index];
}

shared_ptr<ScrollingListItem> ScrollingList::getSelectedItem() {
	return getItem(selectedIndex);
}

void ScrollingList::setItems(const vector<shared_ptr<ScrollingListItem>> &items) {
	allItems = items;
	applyFilter();
}

void ScrollingList::setItemsKeepingScroll(const vector<shared_ptr<ScrollingListItem>> &items) {
	const float scrolledTo = content->y;
	allItems			   = items;
	filterItems();
	updateItems();
	unselect();
	// as far down as there still is list to show
	const float lowest = std::min(topLimit(), height - content->height);
	content->y		   = std::clamp(scrolledTo, lowest, topLimit());
}

bool ScrollingList::viewsMatchItems() {
	if (content->getNumChildren() != static_cast<int>(items.size())) return false;
	for (int i = 0; i < content->getNumChildren(); i++) {
		auto *view = dynamic_cast<ScrollingListItemView *>(content->getChild(i));
		if (view == nullptr || view->item != items[i]) return false;
	}
	return true;
}

void ScrollingList::relayoutViews() {
	float y = 0;
	for (int i = 0; i < content->getNumChildren(); i++) {
		auto *a	  = static_cast<ScrollingListItemView *>(content->getChild(i));
		a->width  = this->width;
		a->height = a->hasCustomHeight() ? a->getCustomHeight() : itemHeight;
		a->layoutSelfAndChildren();
		a->y = y;
		y	 = a->bottom();
	}
	if (!contentHeightExplicitlySet) content->height = y;
}

void ScrollingList::setSearchQuery(const std::string &query) {
	if (searchQuery == query) return;
	searchQuery = query;
	applyFilter();
}

void ScrollingList::applyFilter() {
	filterItems();
	updateItems();
	unselect();
	content->y = topLimit(); // show results from the top
}

void ScrollingList::filterItems() {
	if (searchQuery.empty() || !searchMatches) {
		items = allItems;
	} else {
		items.clear();
		for (auto &item: allItems) {
			if (searchMatches(item, searchQuery)) items.push_back(item);
		}
	}
}

void ScrollingList::setEmptyMessage(Layer *eml) {
	if (emptyMessageLayer) {
		emptyMessageLayer->removeFromParent();
		delete emptyMessageLayer;
		emptyMessageLayer = nullptr;
	}
	this->emptyMessageLayer = eml;
	if (emptyMessageLayer != nullptr) {
		addChild(emptyMessageLayer);
		emptyMessageLayer->position(0, 0);
		emptyMessageLayer->size(size());
		emptyMessageLayer->doLayout();
	}
}

void ScrollingList::touchHeld() {
	// work out which view the touch is on and send the touch.

	auto testTouch = startTouch - glm::vec2(this->x + content->x, this->y + content->y); //content->x, content->y);

	for (int i = 0; i < content->getNumChildren(); i++) {
		auto *t = (ScrollingListItemView *) content->getChild(i);
		if (t->inside(testTouch)) {
			t->touchHeld(this, testTouch.x, testTouch.y, touchingId);
			return;
		}
	}
}

void ScrollingList::onUpdate() {
	Scroller::onUpdate();
	if (emptyMessageLayer != nullptr) {
		emptyMessageLayer->visible = empty();
	}

	if (touchingId != -1 && touchRect.getMaxDimension() < 10 && !touchHeldCalled
		&& g.currFrameTime - touchDownTime > 0.5) {
		touchHeld();
		touchHeldCalled = true;
	}

	if (collapsingCells.size() > 0) {
		// collapse the collapsing cells
		for (int ci = 0; ci < collapsingCells.size(); ci++) {
			auto *c = collapsingCells[ci];

			c->height *= 0.9;
			if (c->height < 0.5) {
				// delete this collapsing cell

				// reset any selections
				selectedIndex = -1;

				// now remove it from items
				for (auto i = items.begin(); i != items.end(); i++) {
					if (*i == c->item) {
						Log::d() << "Found item to delete";

						// do the callback if necessary
						if (itemDeleted) {
							itemDeleted(*i);
						} else {
							Log::e() << "Item deleted but there's no callback";
						}
						// we're gonna erase this item
						items.erase(i);
						break;
					}
				}
				content->removeChild(c);
				collapsingCells.erase(collapsingCells.begin() + ci);
				ci--;
				delete c;
			}
		}

		// readjust positions
		content->stackChildrenVertically();

		// I think you need this to make sure
		// the content is the right height after reomval
		if (!contentHeightExplicitlySet) {
			if (content->getNumChildren() > 0) {
				content->height = content->getLastChild()->bottom();
			}
		}
	}
}

void ScrollingList::collapseAndDeleteCell(ScrollingListItemView *collapsingCell) {
	collapsingCells.push_back(collapsingCell);
}

void ScrollingList::updateItems() {
	Scroller::clear();

	for (auto &item: items) {
		auto *a	 = getNewListItem(item);
		a->width = this->width;
		if (a->hasCustomHeight()) {
			a->height = a->getCustomHeight();
		} else {
			a->height = itemHeight;
		}

		a->layoutSelfAndChildren();

		a->selectedSelf = [this, a]() {
			for (int i = 0; i < content->getNumChildren(); i++) {
				auto *t = (ScrollingListItemView *) content->getChild(i);
				if (t == a) {
					t->item->selected = true;
					selectedIndex	  = i;
				} else {
					t->item->selected = false;
				}
			}

			itemSelected(selectedIndex);
		};

		a->deleteSelf = [this, a]() { collapseAndDeleteCell(a); };

		if (content->getNumChildren() > 0) {
			a->y = content->getLastChild()->bottom();
		}
		addContent(a);
	}
}

void ScrollingList::drawSelfAndChildren() {
	maskOn();

	// draw the bg in the coord space of content
	// because of the translate later
	d.setColor(bgColor);
	Rectf r = *this;

	r.y = -content->y;
	d.drawRect(r);

	int from = 0;
	int to	 = content->getNumChildren();
	for (int i = 0; i < content->getNumChildren(); i++) {
		auto *item = content->getChild(i);

		// don't draw offscreen
		if (item->bottom() + content->y < 0) {
			from = i + 1;
			continue;
		}
		if (item->y + content->y > height) {
			to = i;
			break;
		}
	}

	for (int i = from; i < to; i++) {
		auto *item = (ScrollingListItemView *) content->getChild(i);
		item->draw(d);
	}

	g.setColor(1);

	{
		if (vbo == nullptr) vbo = Vbo::create();
		ScopedTranslate scp(g, x + content->x, y + content->y);
		d.commit(vbo);
		vbo->draw(g);

		for (int i = from; i < to; i++) {
			content->getChild(i)->drawSelfAndChildren();
		}
	}

	if (drawingScrollbar) {
		drawScrollbar();
	}
	if (emptyMessageLayer && emptyMessageLayer->visible) {
		ScopedTranslate scp(g, x, y);
		emptyMessageLayer->draw();
	}
	if (revealHeader) {
		// pull-to-reveal header, drawn last so it sits above the list (still
		// inside this list's clip mask so its hidden portion is clipped).
		drawRevealHeader();
	}
	maskOff();
}

void ScrollingList::setItemHeight(float itemHeight) {
	this->itemHeight = itemHeight;
	for (int i = 0; i < content->getNumChildren(); i++) {
		auto *item	 = content->getChild(i);
		item->height = itemHeight;
		if (i > 0) item->positionUnder(content->getChild(i - 1));
	}
	// updateItems();
}

///////////////////////////////////////////////////////
/// INTERACTIVITY
///

bool ScrollingList::touchDown(float x, float y, int id) {
	if (!canSelect) return true;
	// its a new touch, we only want one touch here
	if (touchingId != -1) return true;
	touchingId		= id;
	touchHeldCalled = false;
	Scroller::touchDown(x, y, id);
	selecting	  = true;
	touchDownTime = g.currFrameTime;
	startTouch	  = glm::vec2(x, y);
	touchRect.setFromCentre(startTouch, 0, 0);
	selectedIndex  = -1;
	auto testTouch = startTouch - glm::vec2(this->x + content->x, this->y + content->y); //content->x, content->y);

	for (int i = 0; i < content->getNumChildren(); i++) {
		auto *t = (ScrollingListItemView *) content->getChild(i);
		if (t->inside(testTouch)) {
			t->item->selected = true;
			selectedIndex	  = i;
		} else {
			t->item->selected = false;
		}
	}

	return true;
}

void ScrollingList::touchMoved(float x, float y, int id) {
	if (!canSelect) return;
	if (id != touchingId) return;
	Scroller::touchMoved(x, y, id);

	touchRect.growToInclude({x, y});
	if (touchRect.getMaxDimension() > 10) {
		selecting = false;
		if (selectedIndex != -1) {
			auto *t			  = (ScrollingListItemView *) content->getChild(selectedIndex);
			t->item->selected = false;
			selectedIndex	  = -1;
			itemSelected(-1);
		}
	}
}

void ScrollingList::cancelTouches() {
	touchingId = -1;
}

void ScrollingList::touchUp(float x, float y, int id) {
	if (touchingId != id) return;
	touchingId = -1;
	if (!canSelect) return;
	Scroller::touchUp(x, y, id);
	if (selecting) {
		itemSelected(selectedIndex);
	}
}

void ScrollingList::select(int itemIndex) {
	for (int i = 0; i < content->getNumChildren(); i++) {
		auto *t = (ScrollingListItemView *) content->getChild(i);

		if (itemIndex == i) {
			t->item->selected = true;
			selectedIndex	  = i;
		} else {
			t->item->selected = false;
		}
	}
	itemSelected(selectedIndex);
}

void ScrollingList::select(std::shared_ptr<ScrollingListItem> item) {
	int foundIndex	 = -1;
	int currentIndex = 0;
	for (auto otherItem: *this) {
		otherItem->selected = item.get() == otherItem.get();
		if (otherItem->selected) {
			foundIndex = currentIndex;
		}
		++currentIndex;
	}
	itemSelected(foundIndex);
}

void ScrollingList::unselect() {
	bool mustCallback = selectedIndex != -1;
	if (selectedIndex != -1) {
		auto *t = (ScrollingListItemView *) content->getChild(selectedIndex);
		if (t != nullptr) {
			t->item->selected = false;
		}
	}
	selecting	  = false;
	selectedIndex = -1;
	if (mustCallback) itemSelected(-1);
}

bool ScrollingList::keyDown(int key) {
	if (key == MZ_KEY_DOWN || key == MZ_KEY_INCREMENT) {
		if (getNumItems() == 0) {
			// do nothing
			return true;
		}

		if (getSelectedIndex() < getNumItems() - 1) {
			focus(getSelectedIndex() + 1);
		}
		return true;
	} else if (key == MZ_KEY_UP || key == MZ_KEY_DECREMENT) {
		if (getSelectedIndex() > 0) {
			focus(getSelectedIndex() - 1);
		} else if (getSelectedIndex() == -1) {
			focus(getNumItems() - 1);
		}
		return true;
	} else if (key == MZ_KEY_RIGHT || key == MZ_KEY_RETURN) {
		if (getSelectedIndex() != -1) {
			select(getSelectedIndex());
		} else if (getNumItems() > 0) {
			select(0);
		}
		return true;
	}
	return false;
}

void ScrollingList::focus(int index) {
	selectedIndex = index;
	for (int i = 0; i < content->getNumChildren(); i++) {
		auto *t = (ScrollingListItemView *) content->getChild(i);
		if (i == index) {
			t->item->selected = true;
			// check scroll
			if (t->bottom() + content->y > height) {
				content->y = height - t->bottom();
			} else if (t->y + content->y < 0) {
				content->y = -t->y;
			}
		} else {
			t->item->selected = false;
		}
	}
	itemFocused(index);
}
