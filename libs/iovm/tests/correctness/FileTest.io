// popen tests removed: not available on WASM

FileTest := UnitTest clone do(
	testFileAsBuffer := method(
		file := Directory with(Directory currentWorkingDirectory) files first
		e := try(
			file asBuffer
			# File exists so we should get here
			assertTrue(true)
		)
		e catch(
			# File exists so we should not get here
			assertTrue(false)
		)
		
		file := File with("Not-#3xistingF1l3" .. ((System thisProcessPid + Date hour) * Date minute))
		e := try(
			file asBuffer
			# File does not exist so we should not get here
			assertTrue(false)
		)
		e catch(
			# File does not exist so we should get here
			assertTrue(true)
		)
	)

	testReadToBufferLengthChecksItsArguments := method(
		// reading from a file that is not open used to read through a null stream
		file := File with("Not-#3xistingF1l3-readToBuffer")
		buffer := Sequence clone
		assertTrue(try(file readToBufferLength(buffer, 10)) error containsSeq("not yet open"))
		assertTrue(try(file readToBufferLength(nil, 10)) error containsSeq("must be a"))
		assertTrue(try(file readToBufferLength(buffer, nil)) error containsSeq("must be a"))
		assertEquals(0, buffer size)

		path := "/tmp/io-FileTest-readToBuffer.txt"
		File with(path) setContents("hello world")
		file := File with(path) openForReading
		assertTrue(try(file readToBufferLength(buffer, -1)) error containsSeq("negative"))
		assertEquals(5, file readToBufferLength(buffer, 5))
		assertEquals("hello", buffer asString)
		file close
		File with(path) remove
	)

	nil
)
