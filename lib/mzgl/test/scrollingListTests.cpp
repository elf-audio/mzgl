#include "tests.h"
#include "Graphics.h"
#include "ScrollingList.h"

#include <memory>
#include <string>
#include <vector>

namespace {
	// a ScrollingList that counts the row views it makes and can say where it is scrolled to
	class CountingList : public ScrollingList {
	public:
		explicit CountingList(Graphics &g)
			: ScrollingList(g, 20) {
			getNewListItem = [this](std::shared_ptr<ScrollingListItem> item) -> ScrollingListItemView * {
				viewsMade++;
				return new ScrollingListItemView(this->g, item);
			};
		}
		int viewsMade = 0;
		float scrolledTo() const { return content->y; }
		void scrollTo(float y) { content->y = y; }
		float contentHeight() const { return content->height; }
		Layer *row(int i) { return content->getChild(i); }
	};

	std::vector<std::shared_ptr<ScrollingListItem>> rows(int n, const std::string &prefix = "row") {
		std::vector<std::shared_ptr<ScrollingListItem>> items;
		for (int i = 0; i < n; i++) {
			items.push_back(std::make_shared<ScrollingListItem>(prefix + std::to_string(i)));
		}
		return items;
	}
} // namespace

TEST_CASE("ScrollingList keeps its row views when it is only laid out again", "[ui][scrollingList]") {
	Graphics g;
	CountingList list(g);
	list.set(0, 0, 100, 60);
	list.setItems(rows(5));
	REQUIRE(list.viewsMade == 5);

	// a view's constructor can do real work (Koala's song row reads the song): a layout used to
	// remake every view
	list.layoutSelfAndChildren();
	list.layoutSelfAndChildren();
	list.layoutSelfAndChildren();
	REQUIRE(list.viewsMade == 5);

	// a new size reaches the views it has, and they are restacked
	list.width = 150;
	list.layoutSelfAndChildren();
	REQUIRE(list.viewsMade == 5);
	for (int i = 0; i < 5; i++) {
		REQUIRE(list.row(i)->width == 150);
		REQUIRE(list.row(i)->y == 20.f * static_cast<float>(i));
	}
	REQUIRE(list.contentHeight() == 100);

	// new items do get new views
	list.setItems(rows(3, "other"));
	REQUIRE(list.viewsMade == 8);
	list.layoutSelfAndChildren();
	REQUIRE(list.viewsMade == 8);
}

TEST_CASE("ScrollingList can replace its items without scrolling back to the top", "[ui][scrollingList]") {
	Graphics g;
	CountingList list(g);
	list.set(0, 0, 100, 60); // three rows showing
	list.setItems(rows(20)); // 400 tall
	list.scrollTo(-200);

	// the same folder read again, one row changed: stays where it was
	auto again = rows(20);
	again[7]   = std::make_shared<ScrollingListItem>("changed");
	list.setItemsKeepingScroll(again);
	REQUIRE(list.scrolledTo() == -200);
	REQUIRE(list.getItem(7)->name == "changed");

	// shorter than where it was scrolled to: as far down as there is list
	list.setItemsKeepingScroll(rows(10)); // 200 tall, 60 showing
	REQUIRE(list.scrolledTo() == -140);

	// shorter than the list itself: the top
	list.setItemsKeepingScroll(rows(2));
	REQUIRE(list.scrolledTo() == 0);

	// setItems() still starts from the top
	list.setItems(rows(20));
	list.scrollTo(-200);
	list.setItems(rows(20));
	REQUIRE(list.scrolledTo() == 0);
}
