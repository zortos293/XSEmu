//! What the Core lets go of only once the GPU is done with it: a chunk's heap, its buffer, the raw views over it (slots
//! of the bindless heap the address directory pointed into) and the section view it was opened from
//! (`resource::Chunk`). The directory stops pointing at them when the chunk goes, so no work submitted after that
//! reaches them; the work already submitted may, so each waits for every queue's work as submitted then, and is
//! released at a later let-go or descriptor sync once that work is done: at once when the queues were idle. Plain Rust.

/// Things let go of, each with the GPU work it waits for: `S` is a stamp of every queue's submitted work.
pub struct Retiring<T, S> {
    items: Vec<(S, T)>,
}

impl<T, S> Default for Retiring<T, S> {
    fn default() -> Self {
        Retiring { items: Vec::new() }
    }
}

impl<T, S> Retiring<T, S> {
    /// `value` is let go of with the queues' work as of now, `stamp`, still able to reach it.
    pub fn retire(&mut self, value: T, stamp: S) {
        self.items.push((stamp, value));
    }

    /// What waits for work now `done`, taken out to drop outside the caller's lock.
    pub fn release(&mut self, done: impl Fn(&S) -> bool) -> Vec<T> {
        let mut gone = Vec::new();
        let mut i = 0;
        while i < self.items.len() {
            if done(&self.items[i].0) {
                gone.push(self.items.swap_remove(i).1);
            } else {
                i += 1;
            }
        }
        gone
    }

    /// What waits.
    pub fn len(&self) -> usize {
        self.items.len()
    }

    pub fn is_empty(&self) -> bool {
        self.items.is_empty()
    }
}

#[cfg(test)]
mod tests {
    use std::sync::{Arc, Mutex};

    use super::Retiring;

    /// A descriptor slot: given back to its pool when it drops.
    struct Slot(u32, Arc<Mutex<Vec<u32>>>);

    impl Drop for Slot {
        fn drop(&mut self) {
            self.1.lock().unwrap().push(self.0);
        }
    }

    /// A slot let go of isn't given back for reuse until the queues have finished the work submitted when it was, and
    /// one let go of later waits for its own; with the queues idle, it goes back at once.
    #[test]
    fn a_slot_is_not_given_back_before_the_work_submitted_while_it_was_reachable_is_done() {
        let free = Arc::new(Mutex::new(Vec::new()));
        let mut r = Retiring::<Slot, u64>::default();
        r.retire(Slot(7, free.clone()), 10);
        r.retire(Slot(8, free.clone()), 12);
        drop(r.release(|&s| s <= 9));
        assert!(free.lock().unwrap().is_empty(), "the queues are short of the work submitted when it went");
        drop(r.release(|&s| s <= 11));
        assert_eq!(*free.lock().unwrap(), [7], "its work is done; the later one waits for its own");
        assert_eq!(r.len(), 1);
        drop(r.release(|&s| s <= 12));
        assert_eq!(*free.lock().unwrap(), [7, 8]);
        r.retire(Slot(9, free.clone()), 12);
        drop(r.release(|&s| s <= 12));
        assert_eq!(*free.lock().unwrap(), [7, 8, 9], "idle queues: back at once");
        assert!(r.is_empty());
    }
}
