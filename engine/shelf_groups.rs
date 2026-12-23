use super::{json, read_shelf, remove_shelf_books, shelf_response, state_lock, sync, Deserialize,
            Error, Path, Serialize, ShelfBook, Value, MAX_RESPONSE};
use std::collections::{BTreeMap, HashMap, HashSet};

type Result<T> = std::result::Result<T, Box<dyn Error>>;
const FILE: &str = "kindle-shelf-groups.json";
const MAX_GROUPS: usize = 63;

#[derive(Clone, Deserialize, Serialize, Eq, PartialEq, Ord, PartialOrd)]
#[serde(deny_unknown_fields)]
pub(super) struct Change<T> {
    revision: u64,
    value: T,
}

#[derive(Clone, Default, Deserialize, Serialize, Eq, PartialEq)]
#[serde(deny_unknown_fields)]
pub(super) struct Organization {
    groups: BTreeMap<String, Change<Option<String>>>,
    members: BTreeMap<String, BTreeMap<String, Change<bool>>>,
    // Both books and groups have stable 128-bit shelf IDs. Reuse the v1 pin map so
    // older devices preserve pins for groups they only know as filters.
    pins: BTreeMap<String, Change<bool>>,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
pub(super) struct BookRef {
    pub(super) id: String,
    pub(super) binding: String,
}

#[derive(Deserialize)]
#[serde(tag = "action", rename_all = "snake_case", deny_unknown_fields)]
pub(super) enum Edit {
    Create { name: String, #[serde(default)] books: Vec<BookRef> },
    MoveToGroup { group: Option<String>, books: Vec<BookRef> },
    SetGroupPinned { group: String, pinned: bool },
    Rename { group: String, name: String },
    Delete { group: String },
    SetMembership { group: String, present: bool, books: Vec<BookRef> },
    SetPinned { pinned: bool, books: Vec<BookRef> },
    Remove { books: Vec<BookRef> },
    MoveBefore { id: String, before: String },
}

fn valid_id(id: &str) -> bool {
    id.len() == 32 && id.bytes().all(|byte| byte.is_ascii_digit() || (b'a'..=b'f').contains(&byte))
}

fn valid_name(name: &str) -> bool {
    !name.is_empty() && name == name.trim() && name.len() <= 96 && !name.chars().any(char::is_control)
}

pub(super) fn matching_books(books: &[ShelfBook], selection: &[BookRef], allow_missing: bool) -> Result<HashSet<String>> {
    if selection.is_empty() { return Err("no books selected".into()); }
    let rows: HashMap<_, _> = books.iter().map(|book| (book.id.as_str(), book)).collect();
    let mut ids = HashSet::new();
    for item in selection {
        if !valid_id(&item.id) || !valid_id(&item.binding) { return Err("invalid shelf selection".into()); }
        match rows.get(item.id.as_str()) {
            Some(book) if book.binding.id()? == item.binding => { ids.insert(item.id.clone()); }
            None if allow_missing => (),
            _ => return Err("shelf selection changed".into()),
        }
    }
    Ok(ids)
}

impl Organization {
    pub(super) fn load(state: &Path) -> Result<Self> {
        let data = sync::load::<Self>(&state.join(FILE), MAX_RESPONSE)?.unwrap_or_default();
        data.validate()?;
        Ok(data)
    }

    pub(super) fn save(&self, state: &Path) -> Result<()> {
        self.validate()?;
        if serde_json::to_vec(self)?.len() > MAX_RESPONSE { return Err("shelf groups are too large".into()); }
        sync::save(&state.join(FILE), self)
    }

    pub(super) fn validate(&self) -> Result<()> {
        if self.active().len() > MAX_GROUPS || self.groups.iter().any(|(id, change)|
            !valid_id(id) || change.revision == 0 || change.value.as_deref().is_some_and(|name| !valid_name(name))) ||
            self.members.iter().any(|(group, members)| !self.groups.contains_key(group) ||
                members.iter().any(|(id, change)| !valid_id(id) || change.revision == 0)) ||
            self.pins.iter().any(|(id, change)| !valid_id(id) || change.revision == 0) {
            return Err("invalid shelf groups".into());
        }
        Ok(())
    }

    pub(super) fn next_revision(&self) -> Result<u64> {
        Ok(self.groups.values().map(|row| row.revision)
            .chain(self.members.values().flat_map(|rows| rows.values().map(|row| row.revision)))
            .chain(self.pins.values().map(|row| row.revision)).max().unwrap_or(0)
            .checked_add(1).ok_or("shelf group revision overflow")?)
    }

    pub(super) fn active(&self) -> Vec<(&str, &str)> {
        let mut groups: Vec<_> = self.groups.iter().filter_map(|(id, change)|
            change.value.as_deref().map(|name| (id.as_str(), name))).collect();
        groups.sort_by_key(|(id, name)| (*name, *id));
        groups
    }

    fn require_group(&self, group: &str) -> Result<()> {
        if !self.groups.get(group).is_some_and(|row| row.value.is_some()) {
            return Err("shelf group is missing".into());
        }
        Ok(())
    }

    fn require_name(&self, name: &str, except: &str) -> Result<()> {
        if !valid_name(name) || self.active().iter().any(|(id, other)| *id != except && *other == name) {
            return Err("invalid or duplicate group name".into());
        }
        Ok(())
    }

    pub(super) fn add_group(&mut self, name: &str, revision: u64) -> Result<String> {
        self.require_name(name, "")?;
        if self.active().len() >= MAX_GROUPS { return Err("too many shelf groups".into()); }
        let group = uuid::Uuid::new_v4().simple().to_string();
        self.groups.insert(group.clone(), Change { revision, value: Some(name.into()) });
        Ok(group)
    }

    pub(super) fn set_member(&mut self, group: &str, id: String, revision: u64, present: bool) {
        self.members.entry(group.into()).or_default().insert(id, Change { revision, value: present });
    }

    pub(super) fn contains(&self, group: &str, id: &str) -> bool {
        self.members.get(group).and_then(|rows| rows.get(id)).is_some_and(|row| row.value)
    }

    fn move_books(&mut self, books: &[ShelfBook], selection: &[BookRef], target: Option<&str>, revision: u64) -> Result<()> {
        if let Some(group) = target { self.require_group(group)?; }
        let selected = matching_books(books, selection, false)?;
        // Existing multi-group membership stays intact until the user explicitly moves the book.
        // Write removals too, so another device cannot restore an older membership.
        self.reconcile_book_keys(books)?;
        for id in selected {
            for (group, rows) in &mut self.members {
                if Some(group.as_str()) != target && rows.get(&id).is_some_and(|r| r.value) {
                    rows.insert(id.clone(), Change { revision, value: false });
                }
            }
            if let Some(group) = target { self.set_member(group, id, revision, true); }
        }
        Ok(())
    }

    pub(super) fn merge(&mut self, other: &Self) {
        fn merge_map<T: Clone + Ord>(target: &mut BTreeMap<String, T>, other: &BTreeMap<String, T>) {
            for (id, incoming) in other {
                if target.get(id).is_none_or(|current| current < incoming) {
                    target.insert(id.clone(), incoming.clone());
                }
            }
        }
        merge_map(&mut self.groups, &other.groups);
        for (group, rows) in &other.members {
            merge_map(self.members.entry(group.clone()).or_default(), rows);
        }
        merge_map(&mut self.pins, &other.pins);
    }

    pub(super) fn reconcile_book_keys(&mut self, shelf: &[ShelfBook]) -> Result<()> {
        for book in shelf {
            let current = book.binding.id()?;
            if current == book.id { continue; }
            for rows in self.members.values_mut().chain(std::iter::once(&mut self.pins)) {
                if let Some(change) = rows.get(&book.id).max(rows.get(&current)).cloned() {
                    rows.insert(current.clone(), change.clone());
                    rows.insert(book.id.clone(), change);
                }
            }
        }
        Ok(())
    }
}

// Manual order is a device display preference. Do not forge reading timestamps
// or add unknown fields to the shared v1 organization document.
const ORDER: &str = "kindle-manual-order.json";

fn manual_order(state: &Path) -> Result<Vec<String>> {
    Ok(sync::load(&state.join(ORDER), MAX_RESPONSE)?.unwrap_or_default())
}

fn response(state: &Path, mut books: Vec<ShelfBook>, data: &Organization) -> Result<Value> {
    let groups = data.active();
    let order = manual_order(state).unwrap_or_default();
    let ranks: HashMap<_,_> = order.iter().enumerate().map(|(i,id)| (id.as_str(), i+1)).collect();
    let mut rows = shelf_response(state, &mut books)?;
    for (book, row) in books.iter().zip(rows.as_array_mut().unwrap()) {
        let mask = groups.iter().enumerate().fold(0_u64, |mask, (index, (group, _))|
            mask | (u64::from(data.contains(group, &book.id)) << index));
        if let Some(rank) = ranks.get(book.id.as_str()) { row["manualRank"] = json!(rank); }
        row["groupMask"] = json!(mask);
        row["pinned"] = json!(data.pins.get(&book.id).is_some_and(|pin| pin.value));
    }
    Ok(json!({"books": rows, "groups": groups.into_iter().map(|(id, name)|
        {
            let mut row = json!({"id":id,"name":name,"pinned":data.pins.get(id).is_some_and(|p| p.value)});
            if let Some(rank) = ranks.get(id) { row["manualRank"] = json!(rank); }
            row
        }).collect::<Vec<_>>()}))
}

pub(super) fn view(state: &Path) -> Result<Value> {
    let _lock = state_lock(state, "kindle-shelf.lock")?;
    response(state, read_shelf(state)?, &Organization::load(state)?)
}

pub(super) fn edit(state: &Path, edit: Edit) -> Result<Value> {
    if let Edit::Remove { books } = &edit {
        remove_shelf_books(state, books, false)?;
        return view(state);
    }
    let _lock = state_lock(state, "kindle-shelf.lock")?;
    let books = read_shelf(state)?;
    let mut data = Organization::load(state)?;
    let revision = data.next_revision()?;
    let mut destination = None;
    match edit {
        Edit::Create { name, books: selection } => {
            let group = data.add_group(name.trim(), revision)?;
            if !selection.is_empty() {
                data.move_books(&books, &selection, Some(&group), revision)?;
                destination = Some(group);
            }
        }
        Edit::MoveToGroup { group, books: selection } => {
            data.move_books(&books, &selection, group.as_deref(), revision)?;
            destination = group;
        }
        Edit::SetGroupPinned { group, pinned } => {
            data.require_group(&group)?;
            data.pins.insert(group, Change { revision, value: pinned });
        }
        Edit::Rename { group, name } => {
            data.require_group(&group)?;
            data.require_name(name.trim(), &group)?;
            data.groups.insert(group, Change { revision, value: Some(name.trim().into()) });
        }
        Edit::Delete { group } => {
            data.require_group(&group)?;
            data.groups.insert(group, Change { revision, value: None });
        }
        Edit::SetMembership { group, present, books: selection } => {
            data.require_group(&group)?;
            for id in matching_books(&books, &selection, false)? {
                data.set_member(&group, id, revision, present);
            }
        }
        Edit::SetPinned { pinned, books: selection } => {
            for id in matching_books(&books, &selection, false)? {
                data.pins.insert(id, Change { revision, value: pinned });
            }
        }
        Edit::MoveBefore { id, before } => {
            let mut ordered: Vec<_> = books.iter().collect();
            ordered.sort_by_key(|b| std::cmp::Reverse(b.last_opened));
            let groups = data.active();
            let mut ids: Vec<_> = ordered.iter().map(|b| b.id.clone()).collect();
            for (group, _) in groups {
                let index = ids.iter().position(|id| data.contains(group,id)).unwrap_or(ids.len());
                ids.insert(index,group.to_string());
            }
            let mut live: HashSet<_> = ids.iter().cloned().collect();
            if id == before || !live.contains(&id) || !live.contains(&before) { return Err("shelf changed".into()); }
            let mut order = manual_order(state)?;
            order.retain(|key| live.remove(key));
            order.extend(ids.into_iter().filter(|key| live.contains(key)));
            order.retain(|key| key != &id);
            let at = order.iter().position(|key| key == &before).ok_or("target disappeared")?;
            order.insert(at, id);
            sync::save(&state.join(ORDER), &order)?;
            return response(state, books, &data);
        }
        Edit::Remove { .. } => unreachable!(),
    }
    let mut result = response(state, books, &data)?;
    if let Some(id) = destination { result["movedTo"] = json!(id); }
    data.save(state)?;
    Ok(result)
}
